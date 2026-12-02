#ifndef GUARD_WILD_ENCOUNTER_H
#define GUARD_WILD_ENCOUNTER_H

// How many slots each kind of wild encounter has. These must match the "fields" at the top of
// src/data/wild_encounters.json (Porymap's encounter fields, or the ER Editor's slot chances),
// and every table must have this many Pokemon. The build checks both (src/wild_encounter.c and
// the template src/data/wild_encounters.json.txt). DexNav shows at most 12 per kind.
#define LAND_WILD_COUNT     12
#define WATER_WILD_COUNT    4
#define ROCK_WILD_COUNT     4
#define FISH_WILD_COUNT     10
#define HONEY_WILD_COUNT    6
#define HIDDEN_WILD_COUNT   3

struct WildPokemon
{
    u8 minLevel;
    u8 maxLevel;
    SpeciesEnum species;
};

struct WildPokemonInfo
{
    u8 encounterRate;
    const struct WildPokemon *wildPokemon;
};

struct WildPokemonHeader
{
    u8 mapGroup;
    u8 mapNum;
    const struct WildPokemonInfo *landMonsInfo;
    const struct WildPokemonInfo *waterMonsInfo;
    const struct WildPokemonInfo *rockSmashMonsInfo;
	const struct WildPokemonInfo *hiddenMonsInfo;
    const struct WildPokemonInfo *fishingMonsInfo;
    const struct WildPokemonInfo *honeyMonsInfo;
};

extern bool8 gIsFishingEncounter;
extern bool8 gIsSurfingEncounter;

extern const struct WildPokemonHeader gWildMonHeaders[];
extern bool8 gIsFishingEncounter;
extern bool8 gIsSurfingEncounter;

void DisableWildEncounters(bool8 disabled);
bool8 StandardWildEncounter(u16 currMetaTileBehavior, u16 previousMetaTileBehavior);
void ScrSpecial_RockSmashWildEncounter(void);
bool8 SweetScentWildEncounter(void);
void BerryWildEncounter(u8 headerId);
bool8 DoesCurrentMapHaveFishingMons(void);
void FishingWildEncounter(u8 rod);
u16 GetLocalWildMon(bool8 *isWaterMon);
u16 GetLocalWaterMon(void);
bool8 UpdateRepelCounter(void);
bool8 TryDoDoubleWildBattle(void);
void HoneyWildEncounter(void);
u16 GetCurrentMapWildMonHeaderId(void);

void CreateWildMon(SpeciesEnum species, u8 level, int useRandomizer);
u16 GetCurrentMapWildMonHeaderId(void);
u8 ChooseWildMonIndex_Land(void);
u8 ChooseWildMonIndex_WaterRock(void);
u8 ChooseHiddenMonIndex(void);
u8 ChooseWildMonLevel(void);

bool8 StandardWildEncounter_Debug(void);

#endif // GUARD_WILD_ENCOUNTER_H
