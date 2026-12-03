/* Asset Workbench stage: 3D Model / Animation / Skeleton (Wave 2 Track 2).
   Owns the Workbench view for: model, module, bmodel, clipmodel, animation, skin, skeleton.
   Register the stage with assetsWorkbench.registerStage('model', spec) in this file only; the backend
   half of the same track is src/backend/asset_stage_model.c (stage id "model"). Until the track lands,
   these types open in the built-in 'decl' stage. Contract: STAGE_CONTRACT.md of the
   assets-tab-redesign campaign. Pure ASCII. */
(function () {
  'use strict';
  if (typeof assetsWorkbench === 'undefined') return;
})();
