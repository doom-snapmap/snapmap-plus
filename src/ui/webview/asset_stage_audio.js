/* Asset Workbench stage: Audio waveform (Wave 2 Track 3).
   Owns the Workbench view for: sound.
   Register the stage with assetsWorkbench.registerStage('audio', spec) in this file only; the backend
   half of the same track is src/backend/asset_stage_audio.c (stage id "audio"). Until the track lands,
   these types open in the built-in 'decl' stage. Contract: STAGE_CONTRACT.md of the
   assets-tab-redesign campaign. Pure ASCII. */
(function () {
  'use strict';
  if (typeof assetsWorkbench === 'undefined') return;
})();
