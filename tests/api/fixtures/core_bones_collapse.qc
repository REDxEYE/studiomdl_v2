// mid has static vertex weights; extra_a moves but is explicitly collapsed. Bone merge protects side.
$modelname "api/core_bones_collapse.mdl"
$cdmaterials "models/api"
$surfaceprop "flesh"
$includemodel "api/none.mdl"

$collapsebones
$alwayscollapse "extra_a"
$alwayscollapse "side"
$bonemerge "side"

$body "biped" "src/core_bones_extra.smd"
$animation "@idle" "src/core_bones_collapse_anim.smd" fps 30
$sequence "idle" "@idle"
