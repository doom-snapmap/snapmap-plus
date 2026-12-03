/* Asset Workbench stage: Environment / Lighting (Wave 2 Track 5).
   Owns the Workbench view for: env, light.
   Register the stage with assetsWorkbench.registerStage('env', spec) in this file only; the backend
   half of the same track is src/backend/asset_stage_env.c (stage id "env"). Until the track lands,
   these types open in the built-in 'decl' stage. Contract: STAGE_CONTRACT.md of the
   assets-tab-redesign campaign. Pure ASCII. */
(function () {
  'use strict';
  if (typeof assetsWorkbench === 'undefined') return;
})();
