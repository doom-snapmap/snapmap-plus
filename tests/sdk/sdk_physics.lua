-- Small value types for the standalone Lua host. The native kit suites run
-- the same operations against the real physics module.
local P, V = {}, {}
V.__index = V
local function vec(x, y, z)
  return setmetatable({ x = x, y = y, z = z }, V)
end
P.vec3 = vec
function V.__add(a, b) return vec(a.x+b.x, a.y+b.y, a.z+b.z) end
function V.__sub(a, b) return vec(a.x-b.x, a.y-b.y, a.z-b.z) end
function V.__mul(a, k) return vec(a.x*k, a.y*k, a.z*k) end
function V:dot(b) return self.x*b.x + self.y*b.y + self.z*b.z end
function V:length() return math.sqrt(self:dot(self)) end
function V:distance(b) return (self-b):length() end
function V:cross(b)
  return vec(self.y*b.z - self.z*b.y, self.z*b.x - self.x*b.z, self.x*b.y - self.y*b.x)
end
function V:normalized()
  local n = self:length()
  return self * (n > 0 and 1/n or 0)
end
function P.to_angles(v)
  assert(v.x ~= 0 or v.y ~= 0 or v.z ~= 0)
  return { pitch = math.deg(math.atan(-v.z, math.sqrt(v.x*v.x + v.y*v.y))),
           yaw = math.deg(math.atan(v.y, v.x)), roll = 0 }
end
function P.angle_vectors(a)
  assert(a.roll == 0)
  local p, y = math.rad(a.pitch), math.rad(a.yaw)
  local sp, cp, sy, cy = math.sin(p), math.cos(p), math.sin(y), math.cos(y)
  return vec(cp*cy, cp*sy, -sp), vec(sy, -cy, 0), vec(sp*cy, sp*sy, cp)
end
function P.boxes_intersect(a, b, c, d)
  return a.x <= d.x and a.y <= d.y and a.z <= d.z and b.x >= c.x and b.y >= c.y and b.z >= c.z
end
function P.box_contains(a, b, p) return P.boxes_intersect(a, b, p, p) end
return P
