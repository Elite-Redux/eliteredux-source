package er.data

import com.google.protobuf.TextFormat
import er.FileGenerator.IND
import er.Generator
import er.GeneratorUtils.data
import er.proto.BattleFrontierBrainMon
import er.proto.BattleFrontierConfig
import er.proto.BattleFrontierFacility
import er.proto.BattleFrontierPool
import er.proto.SpeciesEnum
import er.proto.Type
import java.io.File
import java.io.OutputStreamWriter

// proto/BattleFrontierConfig.textproto: the Frontier's trainers, their pools, win streak ranges,
// facilities (open or closed, Brain teams) and the Battle Factory's rentals.
object FrontierConfig {
  val CONFIG: BattleFrontierConfig by lazy {
    TextFormat.parse(File("../../proto/BattleFrontierConfig.textproto").readText(), BattleFrontierConfig::class.java)
  }

  // every set in gBattleFrontierMons, in its order
  val ALL_SETS by lazy { BattleFrontierMonGenerator.SETS + BattleFrontierMonGenerator.RESTRICTED_SETS }

  // a trainer pool needs this many species to fill a Doubles team; a Factory pool, the rentals and the opponents
  const val MIN_TRAINER_POOL_SPECIES = 4
  const val MIN_FACTORY_POOL_SPECIES = 12

  val POOLS: Map<String, BattleFrontierPool> by lazy {
    val pools = linkedMapOf<String, BattleFrontierPool>()
    for (pool in CONFIG.poolList) {
      require(Regex("[A-Za-z0-9_]+").matches(pool.id)) { "Battle Frontier pool id \"${pool.id}\" can only have letters, digits and _" }
      require(pools.put(pool.id, pool) == null) { "Two Battle Frontier pools are called ${pool.id}" }
    }
    pools
  }

  val BattleFrontierPool.isAny
    get() = speciesList.isEmpty() && typeList.isEmpty()

  // the indexes in gBattleFrontierMons of a pool's sets
  fun setIds(pool: BattleFrontierPool): List<Int> {
    val types = pool.typeList.toSet()
    val species = pool.speciesList.toSet()
    fun matches(id: SpeciesEnum) = id in species || id.data.type in types || id.data.type2 in types
    return ALL_SETS.withIndex().filter { (_, set) -> matches(set.first) }.map { it.index }
  }

  fun checkPool(id: String, minSpecies: Int, user: String) {
    if (id.isEmpty()) return
    val pool = checkNotNull(POOLS[id]) { "$user uses the Battle Frontier pool $id, which doesn't exist" }
    if (pool.isAny) return
    val species = setIds(pool).map { ALL_SETS[it].first }.toSet()
    require(species.size >= minSpecies) {
      "The Battle Frontier pool $id has sets for ${species.size} species (${species.joinToString()}); $user needs at least $minSpecies"
    }
  }

  val TRAINER_IDS: List<String> by lazy {
    val ids = CONFIG.trainerList.map { it.id }
    ids.groupBy { it }.filter { it.value.size > 1 }.keys.let { require(it.isEmpty()) { "Battle Frontier trainers listed twice: ${it.joinToString()}" } }
    ids.forEach { require(Regex("FRONTIER_TRAINER_[A-Z0-9_]+").matches(it)) { "\"$it\" isn't a FRONTIER_TRAINER_ ID" } }
    ids
  }

  fun trainerNumber(id: String, user: String): Int {
    val n = TRAINER_IDS.indexOf(id)
    require(n >= 0) { "$user names the Battle Frontier trainer \"$id\", which isn't in the list" }
    return n
  }

  val FACILITIES: List<BattleFrontierFacility> by lazy {
    val kinds = BattleFrontierFacility.Kind.entries.filter { it != BattleFrontierFacility.Kind.UNRECOGNIZED }
    kinds.map { kind ->
      val list = CONFIG.facilityList.filter { it.kind == kind }
      require(list.size == 1) { "BattleFrontierConfig needs one facility { kind: $kind }, found ${list.size}" }
      list.single()
    }
  }

  fun cString(s: String) = s.replace("\\", "\\\\").replace("\"", "\\\"")
}

// include/generated/constants/battle_frontier_trainers.h
object BattleFrontierTrainerIdsGenerator : Generator {
  override fun generate(writer: OutputStreamWriter) {
    val ids = FrontierConfig.TRAINER_IDS
    val width = ids.maxOf { it.length } + 1
    ids.forEachIndexed { i, id -> writer.appendLine("#define ${id.padEnd(width)} $i") }
    writer.appendLine("#define ${"FRONTIER_TRAINERS_COUNT".padEnd(width)} ${ids.size}")
    writer.appendLine()
    writer.appendLine("// challenges of a win streak with their own trainers; later ones use the last")
    writer.appendLine("#define FRONTIER_TRAINER_STREAKS ${FrontierConfig.CONFIG.streakCount}")
    writer.appendLine("// challenges of a Battle Factory streak with their own rentals; later ones use the last")
    writer.appendLine("#define FACTORY_ROUNDS_COUNT ${FrontierConfig.CONFIG.factoryRoundCount}")
  }
}

// include/generated/data/battle_frontier/battle_frontier_trainers.h: pools, trainers and streak ranges
object BattleFrontierTrainersGenerator : Generator {
  override fun generate(writer: OutputStreamWriter) {
    val config = FrontierConfig.CONFIG
    with(FrontierConfig) {
      writer.appendLine("// A pool is a list of gBattleFrontierMons ids ending with 0xFFFF; an empty one picks from every set.")
      writer.appendLine("const u16 gBattleFrontierPoolAny[] = {0xFFFF};")
      for (pool in POOLS.values) {
        val ids = setIds(pool)
        if (!pool.isAny) require(ids.isNotEmpty()) { "The Battle Frontier pool ${pool.id} has no sets" }
        writer.appendLine("const u16 gBattleFrontierPool_${pool.id}[] = {${(ids.map { it.toString() } + "0xFFFF").joinToString()}};")
      }
      writer.appendLine()

      writer.appendLine("const struct BattleFrontierTrainer gBattleFrontierTrainers[FRONTIER_TRAINERS_COUNT] = {")
      for (t in config.trainerList) {
        require(t.name.length in 1..7) { "Battle Frontier trainer ${t.id}'s name \"${t.name}\" must be 1 to 7 characters" }
        require(t.facilityClass.startsWith("FACILITY_CLASS_")) { "Battle Frontier trainer ${t.id} needs a FACILITY_CLASS_" }
        checkPool(t.pool, MIN_TRAINER_POOL_SPECIES, "Battle Frontier trainer ${t.id}")
        fun words(list: List<String>, what: String): String {
          require(list.size <= 6) { "Battle Frontier trainer ${t.id}'s $what has ${list.size} words (6 at most)" }
          list.forEach { require(Regex("EC_[A-Z0-9_]+(\\([A-Z0-9_]+\\))?").matches(it)) { "Battle Frontier trainer ${t.id}: \"$it\" isn't an easy chat word" } }
          return (list + List(6 - list.size) { "EC_EMPTY_WORD" }).joinToString()
        }
        writer.appendLine(
          """
            |$IND[${t.id}] = {
            |$IND$IND.facilityClass = ${t.facilityClass},
            |$IND$IND.trainerName = _("${cString(t.name)}"),
            |$IND$IND.speechBefore = {${words(t.speechBeforeList, "speech before")}},
            |$IND$IND.speechWin = {${words(t.speechWinList, "speech when winning")}},
            |$IND$IND.speechLose = {${words(t.speechLoseList, "speech when losing")}},
            |$IND$IND.monSet = ${if (t.pool.isEmpty()) "gBattleFrontierPoolAny" else "gBattleFrontierPool_${t.pool}"},
            |$IND},"""
            .trimMargin()
        )
      }
      writer.appendLine("};")
      writer.appendLine()

      require(config.streakCount > 0) { "BattleFrontierConfig needs at least one streak" }
      fun range(first: String, last: String, what: String): String {
        val a = trainerNumber(first, what)
        val b = trainerNumber(last, what)
        require(a <= b) { "$what: $first comes after $last in the trainer list" }
        return "{$first, $last}"
      }
      writer.appendLine("// The trainers met in each challenge of a win streak (battles 1-6), as ranges of trainer IDs")
      writer.appendLine("static const u16 sFrontierTrainerIdRanges[FRONTIER_TRAINER_STREAKS][2] = {")
      config.streakList.forEachIndexed { i, s -> writer.appendLine("$IND${range(s.first, s.last, "Streak ${i + 1}")},") }
      writer.appendLine("};")
      writer.appendLine("// ...and in each challenge's 7th battle")
      writer.appendLine("static const u16 sFrontierTrainerIdRangesHard[FRONTIER_TRAINER_STREAKS][2] = {")
      config.streakList.forEachIndexed { i, s -> writer.appendLine("$IND${range(s.lastBattleFirst, s.lastBattleLast, "Streak ${i + 1}'s last battle")},") }
      writer.appendLine("};")
    }
  }
}

// include/generated/data/battle_frontier/battle_frontier_brains.h: which facilities are open and the Brains' teams
object BattleFrontierBrainsGenerator : Generator {
  private fun writeMon(mon: BattleFrontierBrainMon, writer: OutputStreamWriter, where: String) {
    val abilities = mon.species.data.abilityList
    val abilityNum =
      if (mon.ability == er.proto.AbilityEnum.ABILITY_NONE) "FRONTIER_BRAIN_ABILITY_RANDOM"
      else abilities.indexOf(mon.ability).also { require(it >= 0) { "$where: ${mon.species} doesn't have ${mon.ability}" } }.toString()
    require(mon.iv in 0..31) { "$where: IVs are 0 to 31" }
    val evs = listOf(mon.hpEv, mon.atkEv, mon.defEv, mon.speEv, mon.spatkEv, mon.spdefEv)
    require(evs.all { it in 0..255 }) { "$where: EVs are 0 to 255 each" }
    require(mon.moveCount in 1..4) { "$where: a Pokemon needs 1 to 4 moves" }
    writer.appendLine(
      """
        |$IND$IND$IND{
        |$IND$IND$IND$IND.species = ${mon.species},
        |$IND$IND$IND$IND.heldItem = ${mon.item},
        |$IND$IND$IND$IND.fixedIV = ${mon.iv},
        |$IND$IND$IND$IND.nature = ${mon.nature},
        |$IND$IND$IND$IND.evs = {${evs.joinToString()}},
        |$IND$IND$IND$IND.moves = {${(mon.moveList.map { it.name } + List(4 - mon.moveCount) { "MOVE_NONE" }).joinToString()}},
        |$IND$IND$IND$IND.abilityNum = $abilityNum,
        |$IND$IND$IND$IND.hpType = ${if (mon.hasHpType() && mon.hpType != Type.TYPE_NONE) mon.hpType.name else "FRONTIER_BRAIN_HP_TYPE_RANDOM"},
        |$IND$IND$IND},"""
        .trimMargin()
    )
  }

  override fun generate(writer: OutputStreamWriter) {
    val facilities = FrontierConfig.FACILITIES
    writer.appendLine("static const bool8 sFrontierFacilityOpen[NUM_FRONTIER_FACILITIES] = {")
    for (f in facilities) writer.appendLine("$IND[FRONTIER_FACILITY_${f.kind}] = ${if (f.closed) "FALSE" else "TRUE"},")
    writer.appendLine("};")
    writer.appendLine()
    writer.appendLine("// [facility][0: Silver Symbol, 1: Gold Symbol][Pokemon]; evs are HP, Atk, Def, Speed, Sp. Atk, Sp. Def")
    writer.appendLine("static const struct FrontierBrainMon sFrontierBrainsMons[NUM_FRONTIER_FACILITIES][2][FRONTIER_PARTY_SIZE] = {")
    for (f in facilities) {
      writer.appendLine("$IND[FRONTIER_FACILITY_${f.kind}] = {")
      for ((symbol, team) in listOf("Silver" to f.silverList, "Gold" to f.goldList)) {
        require(team.size == 3) { "The ${f.kind} Brain's $symbol Symbol team has ${team.size} Pokemon (it needs 3)" }
        writer.appendLine("$IND$IND// $symbol Symbol")
        writer.appendLine("$IND$IND{")
        team.forEachIndexed { i, mon -> writeMon(mon, writer, "The ${f.kind} Brain's $symbol Symbol Pokemon ${i + 1}") }
        writer.appendLine("$IND$IND},")
      }
      writer.appendLine("$IND},")
    }
    writer.appendLine("};")
  }
}

// include/generated/data/battle_frontier/battle_factory_rounds.h: the pools the Battle Factory rents from
object BattleFactoryRoundsGenerator : Generator {
  override fun generate(writer: OutputStreamWriter) {
    val rounds = FrontierConfig.CONFIG.factoryRoundList
    require(rounds.isNotEmpty()) { "BattleFrontierConfig needs at least one factory_round" }
    fun pool(id: String) = if (id.isEmpty()) "gBattleFrontierPoolAny" else "gBattleFrontierPool_$id"
    val used = (rounds.flatMap { listOf(it.pool, it.experiencedPool) }.filter { it.isNotEmpty() } ).distinct()
    rounds.forEachIndexed { i, r ->
      FrontierConfig.checkPool(r.pool, FrontierConfig.MIN_FACTORY_POOL_SPECIES, "Battle Factory round ${i + 1}")
      FrontierConfig.checkPool(r.experiencedPool, FrontierConfig.MIN_FACTORY_POOL_SPECIES, "Battle Factory round ${i + 1}")
    }
    writer.appendLine("extern const u16 gBattleFrontierPoolAny[];")
    for (id in used) writer.appendLine("extern const u16 gBattleFrontierPool_$id[];")
    writer.appendLine()
    writer.appendLine("static const struct FactoryRound {")
    writer.appendLine("${IND}const u16 *pool;")
    writer.appendLine("$IND// for players who have rented many times")
    writer.appendLine("${IND}const u16 *experiencedPool;")
    writer.appendLine("} sFactoryRounds[FACTORY_ROUNDS_COUNT] = {")
    for (r in rounds) writer.appendLine("$IND{${pool(r.pool)}, ${pool(r.experiencedPool.ifEmpty { r.pool })}},")
    writer.appendLine("};")
  }
}
