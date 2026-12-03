/* Asset Workbench stage: Material / Virtual Texture (Wave 2 Track 1).
   Owns the Workbench view for: material, image, decal.
   Register the stage with assetsWorkbench.registerStage('material', spec) in this file only; the backend
   half of the same track is src/backend/asset_stage_material.c (stage id "material"). Until the track lands,
   these types open in the built-in 'decl' stage. Contract: STAGE_CONTRACT.md of the
   assets-tab-redesign campaign. Pure ASCII. */
(function () {
  'use strict';
  if (typeof assetsWorkbench === 'undefined') return;
})();
