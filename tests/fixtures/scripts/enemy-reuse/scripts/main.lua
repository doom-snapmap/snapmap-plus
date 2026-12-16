api = 1
local enemy = require("enemy")
enemy.on_spawn("actors/placed", function(self, state)
  assert(self:wound_effect("wounds/shell", "FX_CINEMATIC_2"))
  state.registered = true
end)
local brain = {}
function brain.spawn(self, state)
  assert(state.registered and enemy.state(self) == state)
  self.state.live = true
end
function brain.think(self) assert(self.state.live) end
function brain.damage(self, hit) assert(hit.amount == 37) end
function brain.remove(self) self.state.live = nil end
enemy.bind("actors/placed", brain)
