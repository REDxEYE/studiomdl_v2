// combo.qc with the eye controllers in its $model block, before the eyelid control binds eyes_updown
$modelname "api/combo_eyes.mdl"
$cdmaterials "models/api"
$surfaceprop "flesh"
$includemodel "api/none.mdl"

$model "combo" "src/combo.dmx" {
	flexcontroller eyes range -45 45 eyes_updown eyes_rightleft
}
