/* Sparse idMat3 -> WebGL transform regression coverage. */
'use strict';
const path=require('path');
const tx=require(path.join(__dirname,'..','src','ui','webview','prefab_transform.js'));
let failures=0;
function check(value,message){if(!value){console.error('[FAIL] '+message);failures++;}}
function near(a,b){return Math.abs(a-b)<1e-5;}
function vecNear(actual,wanted,message){
  check(actual.length===wanted.length && actual.every((v,i)=>near(v,wanted[i])),
        message+' (got '+Array.from(actual).join(', ')+')');
}

const sparse=tx.orientationAxes({mat:{
  'mat[0]':{x:Math.SQRT1_2,z:-Math.SQRT1_2},
  'mat[1]':{x:0},
  'mat[2]':{x:Math.SQRT1_2,z:Math.SQRT1_2}
}});
vecNear(sparse[1],[0,1,0],'missing diagonal components inherit idMat3 identity');

vecNear(tx.vec3({y:115,z:216},[16,128,64]),[16,115,216],
        'saved scale components override rather than erase inherited entityDef dimensions');

const quarterTurn=tx.orientationAxes({mat:{
  'mat[0]':{x:0,y:1}, 'mat[1]':{x:-1,y:0}
}});
const rotated=tx.composeMatrix([10,20,30],quarterTurn,[2,3,4]);
vecNear(tx.transformPoint(rotated,1,0,0),[10,22,30],
        'saved mat[0] is the complete local-X axis, not a transposed row');
vecNear(tx.transformPoint(rotated,0,1,0),[7,20,30],
        'saved mat[1] is the complete local-Y axis');
vecNear(tx.transformPoint(rotated,0,0,1),[10,20,34],
        'omitted mat[2] retains the local-Z identity axis');

const block=tx.composeBottomAnchoredBox([10,20,30],quarterTurn,[2,6,8]);
vecNear(tx.transformPoint(block,0,0,-.5),[10,20,30],
        'centered proxy minimum shares the cooked block bottom origin');
vecNear(tx.transformPoint(block,0,0,.5),[10,20,38],
        'centered proxy maximum preserves the full block height');

const sideways=tx.orientationAxes({mat:{
  'mat[0]':{x:0,z:-1}, 'mat[1]':{y:1}, 'mat[2]':{x:1,z:0}
}});
const sidewaysBlock=tx.composeBottomAnchoredBox([1,2,3],sideways,[4,6,8]);
vecNear(tx.transformPoint(sidewaysBlock,0,0,-.5),[1,2,3],
        'bottom anchoring follows a rotated local-Z axis');
vecNear(tx.transformPoint(sidewaysBlock,0,0,.5),[9,2,3],
        'rotated block dimensions extend along the saved basis axis');

/* Grab frame. PrefabPopulate stores local = (world - grabPoint) x transpose(grabAxis), with grabAxis the
   hovered entity's idMat3; the preview must undo it with local x grabAxis. */
function rowTimes(v,m){return [0,1,2].map(c=>v[0]*m[0][c]+v[1]*m[1][c]+v[2]*m[2][c]);}
function transpose(m){return [0,1,2].map(r=>[m[0][r],m[1][r],m[2][r]]);}
function populate(world,axes,grabPoint,grabAxis){
  const t=transpose(grabAxis);
  return {position:rowTimes(world.map((v,i)=>v-grabPoint[i]),t), axes:axes.map(a=>rowTimes(a,t))};
}
const c30=Math.cos(Math.PI/6), s30=Math.sin(Math.PI/6);
const tilt=[[1,0,0],[0,c30,s30],[0,-s30,c30]];               /* 30 degrees about X, a ramp */
const yaw90=[[0,1,0],[-1,0,0],[0,0,1]];
const mirrored=[[-1,0,0],[0,0,1],[0,1,0]];                    /* det -1, a mirrored module copy */
const identity=[[1,0,0],[0,1,0],[0,0,1]];
const grabPoint=[100,-40,12];
const layout=[
  {world:[100,-40,0], axes:tilt},          /* hovered marked ramp */
  {world:[356,-40,0], axes:identity},      /* default-size marked box */
  {world:[100,216,0], axes:yaw90},         /* yawed unmarked box */
  {world:[-28,-40,64], axes:mirrored}];
for (const anchor of [tilt, yaw90, mirrored]) {
  const doc={grabAxis:{mat:anchor.map(r=>({x:r[0],y:r[1],z:r[2]}))}};
  const frame=tx.grabFrame(doc);
  for (const e of layout) {
    const stored=populate(e.world,e.axes,grabPoint,anchor);
    const shown=tx.applyFrame(stored.position,stored.axes,frame);
    vecNear(shown.position,e.world.map((v,i)=>v-grabPoint[i]),
            'preview position is world relative to the grab point');
    for (let r=0;r<3;r++) vecNear(shown.axes[r],e.axes[r],'preview axis '+r+' is the world axis');
  }
}
/* Without the frame the tilted anchor shows the whole group rotated. */
const oldView=populate(layout[1].world,identity,grabPoint,tilt);
check(Math.abs(oldView.axes[2][2]-1)>.1,'an unframed tilted anchor visibly tilts the preview');
vecNear(tx.grabFrame({grabAxis:{mat:[{x:0,y:0,z:0},{x:0,y:0,z:0},{x:0,y:0,z:0}]}})[0],[1,0,0],
        'a degenerate grabAxis falls back to identity');
vecNear(tx.grabFrame({})[2],[0,0,1],'a prefab without grabAxis uses identity');
vecNear(tx.grabFrame({grabAxis:{mat:{'mat[0]':{x:0,y:-1},'mat[1]':{x:1,y:0}}}})[1],[1,0,0],
        'a sparse grabAxis inherits identity components like any idMat3');
vecNear(tx.vec3({z:16},tx.BLOCKING_DEFAULT_SIZE),[16,128,16],
        'omitted Blocking Box dimensions fall back to the blocking entityDef size');

const scene=JSON.stringify({entities:[
  {entityDef:{inherit:'snapmaps/volume/blocking',state:{edit:{flags:{noFlood:true},blockDemons:true}}}},
  {entityDef:{inherit:'snapmaps/volume/blocking',state:{edit:{flags:{noFlood:true}}}}},
  {entityDef:{inherit:'snapmaps/volume/blocking',state:{edit:{}}}},
  {entityDef:{inherit:'snapmaps/triggers/box',state:{edit:{flags:{noFlood:true}}}}}]});
check(tx.countNavigationBoxes(scene)===2,'Prefab Details counts only Blocking Boxes ticked for AI Navigation');
check(tx.countNavigationBoxes('not json')===0,'an unreadable scene counts no navigation boxes');
const commented='{/*camera yaw*/\n   "cameraYaw" : 90.0,/*entities*/\n   "entities" : [{/*entity*/ "displayName" : "a /*not a comment*/ \\" b",'+
  '"entityDef" : {"inherit" : "snapmaps/volume/blocking","state" : {"edit" : {"flags" : {/*x*/"noFlood" : true}}}}}]}';
check(tx.parseScene(commented).entities[0].displayName==='a /*not a comment*/ " b',
      'scene comments are dropped outside strings and kept inside them');
check(tx.countNavigationBoxes(commented)===1,'a serializer-commented scene still counts its navigation boxes');
const withBlock=commented.slice(0,-1)+',\n"snapmap-plus":{"format":3,"description":"d","tags":[],"mods":[],"summary":{"entities":[1]}}}';
const parsedBlock=tx.parseScene(withBlock);
check(!('snapmap-plus' in parsedBlock) && parsedBlock.entities.length===1 && tx.countNavigationBoxes(withBlock)===1,
      'the product block is skipped: the scene reads as the engine wrote it');
const withEarlierBlock=commented.slice(0,-1)+',\n"snapmapPlus":{"format":1,"description":"d","tags":[],"mods":[],"summary":{"entities":[1]}}}';
const parsedEarlier=tx.parseScene(withEarlierBlock);
check(!('snapmapPlus' in parsedEarlier) && parsedEarlier.entities.length===1 && tx.countNavigationBoxes(withEarlierBlock)===1,
      'the block an earlier version wrote under its own key is skipped the same way');
let threw=false; try { tx.parseScene('{/* open'); } catch (e) { threw=true; }
check(threw,'an unterminated comment is a parse error');
const lineCommented='{// a hand note with "quotes", a { and a [\n"entities" : [ // one entity\n{"displayName" : "http://kept // here",'+
  '"entityDef" : {"inherit" : "snapmaps/volume/blocking","state" : {"edit" : {"flags" : {"noFlood" : true}}}}}]} // done';
check(tx.parseScene(lineCommented).entities[0].displayName==='http://kept // here' && tx.countNavigationBoxes(lineCommented)===1,
      'line comments are dropped outside strings too, whatever they hold, and kept inside them');
check(tx.navigationFlags('','snapmaps/volume/blocking',{blockDemons:true}).blockDemons===true &&
      !tx.navigationFlags('','snapmaps/volume/blocking',{blockDemons:true}).marked,
      'Block Demons alone is not the AI Navigation tick');

/* Module placement: the orientation table is the backend's (backend/module_orientation.h). */
{
  const fs=require('fs');
  const header=fs.readFileSync(path.join(__dirname,'..','src','backend','module_orientation.h'),'utf8');
  const rows=(header.match(/SH_MODULE_ORIENT\[8\]\[4\]\s*=\s*\{([\s\S]*?)\};/)||[])[1]||'';
  const fromC=(rows.match(/\{[^{}]*\}/g)||[]).map(r=>r.replace(/[{}\s]/g,'').split(',').map(Number));
  check(JSON.stringify(fromC)===JSON.stringify(tx.MODULE_ORIENT) && fromC.length===8,'the eight module orientations match the backend table');
  for (let o=0;o<8;o++) {
    const m=tx.MODULE_ORIENT[o], frame=tx.moduleFrame(o);
    const placed=tx.applyFrame([3,5,2],[[1,0,0],[0,1,0],[0,0,1]],frame);
    vecNear(placed.position,[m[0]*3+m[1]*5,m[2]*3+m[3]*5,2],'orientation '+o+' maps module-local x/y as the backend does');
    const det=frame[0][0]*frame[1][1]-frame[0][1]*frame[1][0];
    check(det===(o<4?1:-1),'orientation '+o+' is '+(o<4?'a turn':'a reflection'));
  }
  vecNear(tx.moduleFrame(9)[0],[1,0,0],'an unknown orientation is code 0');
  vecNear(tx.moduleFrame(1.5)[1],[0,1,0],'a fractional orientation is code 0');
  const placed=tx.placeInModule([0,3840,0],[[0,1,0],[-1,0,0],[0,0,1]],[100,200,0],tx.moduleFrame(2));
  vecNear(placed.position,[100,-3640,0],'an entity in a half-turned module is placed by its origin and turn');
  vecNear(placed.axes[0],[0,-1,0],'and its axes turn with the module');
  const P='maps/modules/palettes/mega_blessed/';
  check(tx.modulePaletteModel('maps/modules/ind_dlc/ind_totally_blank_room_4x.decl')===P+'ind_dlc/ind_totally_blank_room_4x.bmodel',
        'a stock module draws its palette model');
  check(tx.modulePaletteModel('maps/modules/smpgrid/v1/m/5120_5120_3392.decl')===P+'smpgrid/v1/m/5120_5120_3392.bmodel' &&
        tx.modulePaletteModel('maps/modules/mods/abc/hall.decl')===P+'mods/abc/hall.bmodel',
        'Grid Rooms and mod modules ask for the names the backend derives');
  check(tx.modulePaletteModel('MAPS\\Modules\\x\\y.DECL')===P+'x/y.bmodel','separators and the prefix case are normalized');
  check(tx.modulePaletteModel('0_ind_totally_blank_room_4x')==='' && tx.modulePaletteModel('maps/modules/../x.decl')==='' &&
        tx.modulePaletteModel('maps/modules/palettes/mega_blessed/a.bmodel')==='' && tx.modulePaletteModel('')==='' &&
        tx.modulePaletteModel(null)==='','names outside maps/modules/ ask for nothing');
}

if(failures){console.error('prefab_transform_test: '+failures+' failure(s)');process.exit(1);}
console.log('prefab_transform_test: OK');
