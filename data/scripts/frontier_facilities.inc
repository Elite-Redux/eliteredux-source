@ The facilities' attendants call this after setting VAR_FRONTIER_FACILITY: a closed facility
@ (BattleFrontierConfig.textproto) turns the player away.
BattleFrontier_EventScript_CheckFacilityOpen::
	special IsFrontierFacilityOpen
	compare VAR_RESULT, FALSE
	goto_if_eq BattleFrontier_EventScript_FacilityClosed
	return

BattleFrontier_EventScript_FacilityClosed::
	msgbox BattleFrontier_Text_FacilityClosed, MSGBOX_DEFAULT
	release
	end

BattleFrontier_Text_FacilityClosed:
	.string "I'm sorry, but this facility isn't\n"
	.string "open yet.\p"
	.string "Please come back another time!$"
