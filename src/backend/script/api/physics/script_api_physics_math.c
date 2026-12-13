/* idAngles uses degrees, positive pitch down and the basis forward, left, up. */
#include "physics.h"

#define RAD (3.14159265358979323846 / 180.0)

void ph_angles(lua_State *L, int arg, const char *call, float out[3])
{
    static const char *const keys[] = {"pitch", "yaw", "roll"};
    int i;
    arg = lua_absindex(L, arg);
    luaL_checktype(L, arg, LUA_TTABLE);
    for (i = 0; i < 3; i++) {
        lua_getfield(L, arg, keys[i]);
        if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_rawgeti(L, arg, i+1); }
        out[i] = (float)sh_script_api_check_number(L, -1, call, keys[i]);
        lua_pop(L, 1);
    }
}

void ph_axis(const float a[3], float m[9])
{
    double cp = cos(a[0]*RAD), sp = sin(a[0]*RAD), cy = cos(a[1]*RAD), sy = sin(a[1]*RAD);
    double cr = cos(a[2]*RAD), sr = sin(a[2]*RAD);
    m[0] = (float)(cp*cy); m[1] = (float)(cp*sy); m[2] = (float)-sp;
    m[3] = (float)(sr*sp*cy - cr*sy); m[4] = (float)(sr*sp*sy + cr*cy); m[5] = (float)(sr*cp);
    m[6] = (float)(cr*sp*cy + sr*sy); m[7] = (float)(cr*sp*sy - sr*cy); m[8] = (float)(cr*cp);
}

void ph_push_angles(lua_State *L, const float m[9])
{
    double h = hypot(m[0], m[1]);
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, atan2(-m[2],h) / RAD); lua_setfield(L,-2,"pitch");
    lua_pushnumber(L, (h > 1e-6 ? atan2(m[1],m[0]) : atan2(-m[3],m[4])) / RAD); lua_setfield(L,-2,"yaw");
    lua_pushnumber(L, h > 1e-6 ? atan2(m[5],m[8]) / RAD : 0); lua_setfield(L,-2,"roll");
}

void ph_read_rotation(lua_State *L, int arg, const char *call, ph_rotation *r)
{
    int i;
    double len;
    memset(r, 0, sizeof *r);
    sh_script_api_check_vec(L,arg,call,"a pivot",r->origin);
    sh_script_api_check_vec(L,arg+1,call,"a rotation axis",r->axis);
    r->degrees = (float)sh_script_api_check_number(L,arg+2,call,"degrees");
    len = hypot(hypot(r->axis[0],r->axis[1]),r->axis[2]);
    if (!len) sh_script_refuse(L, "\"%s\" needs a nonzero rotation axis", call);
    for (i=0; i<3; ++i) r->axis[i] = (float)(r->axis[i]/len);
}

static int l_vec3(lua_State *L)
{
    float vec[3];
    int i;
    for (i = 0; i < 3; i++) {
        double v = sh_script_api_check_number(L,i+1,"vec3","a coordinate");
        if (fabs(v)>1e9) return sh_script_refuse(L, "\"vec3\" needs coordinates within one billion units");
        vec[i] = (float)v;
    }
    sh_script_api_push_vec(L,vec);
    return 1;
}

static int l_angle_vectors(lua_State *L)
{
    float a[3], m[9];
    ph_angles(L,1,"angle_vectors",a);
    ph_axis(a,m);
    m[3] = -m[3]; m[4] = -m[4]; m[5] = -m[5];
    sh_script_api_push_vec(L,m);
    sh_script_api_push_vec(L,m+3);
    sh_script_api_push_vec(L,m+6);
    return 3;
}

static int l_to_angles(lua_State *L)
{
    float m[9] = {0};
    sh_script_api_check_vec(L,1,"to_angles","a direction",m);
    if (!m[0] && !m[1] && !m[2]) return sh_script_refuse(L, "\"to_angles\" needs a nonzero direction");
    m[4] = m[8] = 1;
    ph_push_angles(L,m);
    return 1;
}

static int transform(lua_State *L, const char *call, int local)
{
    const sh_script_engine *e = sh_script_api_engine();
    float a[9], o[3] = {0}, v[3], out[3];
    void *ent;
    int i,j;
    sh_script_api_check_vec(L,2,call,"a point",v);
    if (!lua_isnoneornil(L,3)) luaL_checktype(L,3,LUA_TBOOLEAN);
    ent = sh_script_api_entity(L,1,call,NULL);
    if (!ent || !e || !e->axis || !e->axis(ent,a) ||
        (!lua_toboolean(L,3) && (!e->origin || !e->origin(ent,o)))) {
        lua_pushnil(L);
        return 1;
    }
    for (i=0; i<3; i++) {
        out[i] = local ? 0 : o[i];
        for (j=0; j<3; j++) out[i] += local ? a[3*i+j]*(v[j]-o[j]) : a[3*j+i]*v[j];
    }
    sh_script_api_push_vec(L,out);
    return 1;
}

static int l_to_local(lua_State *L) { return transform(L,"to_local",1); }
static int l_to_world(lua_State *L) { return transform(L,"to_world",0); }

static void quat(lua_State *L, int index, double q[4])
{
    float a[3];
    double c[3],s[3];
    int i;
    ph_angles(L,index,"slerp",a);
    for (i=0; i<3; i++) { c[i]=cos(a[i]*RAD/2); s[i]=sin(a[i]*RAD/2); }
    q[0]=c[1]*c[0]*s[2]-s[1]*s[0]*c[2];
    q[1]=c[1]*s[0]*c[2]+s[1]*c[0]*s[2];
    q[2]=s[1]*c[0]*c[2]-c[1]*s[0]*s[2];
    q[3]=c[1]*c[0]*c[2]+s[1]*s[0]*s[2];
}

static int l_slerp(lua_State *L)
{
    double t=sh_script_api_check_number(L,3,"slerp","a fraction");
    double a[4], b[4], d=0, u=1-t, v=t, norm=0, x,y,z,w;
    float m[9] = {0};
    int i;
    if (t<0 || t>1) return sh_script_refuse(L,"\"slerp\" needs a fraction from 0 to 1");
    quat(L,1,a); quat(L,2,b);
    for (i=0; i<4; i++) d+=a[i]*b[i];
    if (d<0) { for (i=0; i<4; i++) b[i]=-b[i]; d=-d; }
    if (d<0.9995) {
        double theta=acos(d);
        u=sin(u*theta)/sin(theta);
        v=sin(v*theta)/sin(theta);
    }
    for (i=0; i<4; i++) { a[i]=u*a[i]+v*b[i]; norm+=a[i]*a[i]; }
    norm=sqrt(norm);
    x=a[0]/norm; y=a[1]/norm; z=a[2]/norm; w=a[3]/norm;
    m[0]=(float)(1-2*(y*y+z*z)); m[1]=(float)(2*(x*y+w*z)); m[2]=(float)(2*(x*z-w*y));
    m[3]=(float)(2*(x*y-w*z)); m[4]=(float)(1-2*(x*x+z*z)); m[5]=(float)(2*(y*z+w*x));
    m[8]=(float)(1-2*(x*x+y*y));
    ph_push_angles(L,m);
    return 1;
}

static int boxes(lua_State *L, const char *call, int pair)
{
    float b[4][3];
    int i, yes=1;
    for (i=0; i<3+pair; i++) sh_script_api_check_vec(L,i+1,call,"a point",b[i]);
    if (!pair) memcpy(b[3],b[2],sizeof b[3]);
    for (i=0; i<3; i++) {
        if (b[0][i]>b[1][i] || b[2][i]>b[3][i]) return sh_script_refuse(L,"\"%s\" needs ordered bounds",call);
        if (b[0][i]>b[3][i] || b[2][i]>b[1][i]) yes=0;
    }
    lua_pushboolean(L,yes);
    return 1;
}

static int l_box_contains(lua_State *L) { return boxes(L,"box_contains",0); }
static int l_boxes_intersect(lua_State *L) { return boxes(L,"boxes_intersect",1); }

#include "script_api_physics_math.gen.h"

void ph_register_math(void)
{
    sh_script_api_add_rows(k_api_physics_math,K_API_PHYSICS_MATH_COUNT);
}
