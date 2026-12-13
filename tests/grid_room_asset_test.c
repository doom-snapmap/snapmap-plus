#include "../src/backend/grid_room_asset.h"
#include "../src/backend/grid_room_decl.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct reader {const char *root;unsigned calls,releases;char requested[768];} reader;
static unsigned char *read_source(void *context,const char *name,size_t *length)
{
    reader *r=(reader*)context;FILE *f;char path[2048];long n;unsigned char *data;
    ++r->calls;strcpy(r->requested,name);*length=0;
    if(!r->root)return NULL;
    /* Test extraction stores catalog text under its pindex name. */
    if(!strncmp(name,"generated/decls/snapmoduleinfo/",31)){
        size_t k=strlen(name+31);assert(k>=5);
        snprintf(path,sizeof path,"%s/%.*s",r->root,(int)(k-5),name+31);
    }else if(!strncmp(name,"generated/maps/modules/",23)&&strstr(name,".baas_")){
        const char *extension=strstr(name,".baas_");
        snprintf(path,sizeof path,"%s/%.*s.%s",r->root,(int)(extension-(name+10)),name+10,extension+2);
    }else snprintf(path,sizeof path,"%s/%s",r->root,name);
    f=fopen(path,"rb");if(!f)return NULL;
    fseek(f,0,SEEK_END);n=ftell(f);rewind(f);assert(n>0&&n<64*1024*1024);
    data=(unsigned char*)malloc((size_t)n);assert(data);
    assert(fread(data,1,(size_t)n,f)==(size_t)n);fclose(f);*length=(size_t)n;return data;
}
static void release(void *context,void *p){++((reader*)context)->releases;free(p);}
/* A legal empty BML, under just the installed binary name. */
static unsigned char *read_model(void *context,const char *name,size_t *length)
{
    unsigned char *p;
    if(strcmp(name,(const char*)context))return NULL;
    p=(unsigned char*)calloc(16,1);assert(p);memcpy(p,"\x1bLMB",4);*length=16;return p;
}
static void free_model(void *context,void *p){(void)context;free(p);}
static void binary_aliases(void)
{
    const char *models[]={
        "v1/m/15360_15360_10176/models/maps/game/snapmaps/industrial_dlc/ind_big_blank_room_4x/ind_big_blank_room_4x_blueprint_floor_00",
        "v1/c/6000_5000_4500/models/maps/game/snapmaps/classic/connections/classic_blank_room_blueprint_floor_00",
        "v1/c/6000_5000_4500/models/maps/game/snapmaps/classic/connections/classic_blank_room_clipping",
        "v1/c/6000_5000_4500/models/maps/game/snapmaps/classic/connections/classic_blank_room_aas",
        "v1/c/6000_5000_4500/models/maps/game/snapmaps/classic/connections/classic_blank_room_geo"
    };
    unsigned i,j;
    for(i=0;i<sizeof models/sizeof models[0];++i){
        char path[768],want[768],source[768],*key=NULL;
        reader r={0};size_t n;unsigned char *bytes;
        for(j=0;j<4;++j){
            int clip=j>=2;
            const char *prefix=j%2?"generated":"cooked";
            snprintf(path,sizeof path,"%s/%s/smpgrid/%s.%s",prefix,clip?"cm":"model",models[i],clip?"bcm":"bmodel");
            snprintf(want,sizeof want,clip?"generated/cm/smpgrid/%s.bcm":"smpgrid/%s.lwo",models[i]);
            assert(sh_grid_asset_canonical(path,&key)==1&&!strcmp(key,want));free(key);
            assert(sh_grid_asset_open(path,read_source,release,&r,&bytes,&n)==-1);
            snprintf(source,sizeof source,clip?"cooked/cm/%s.bcm":"generated/model/%s.bmodel",strstr(models[i],"models/"));
            assert(!strcmp(r.requested,source)&&!bytes&&!n);
            if(!clip){
                snprintf(source,sizeof source,"cooked/model/%s.bmodel",strstr(models[i],"models/"));
                assert(sh_grid_asset_open(path,read_model,free_model,source,&bytes,&n)==1);
                assert(n==16&&!memcmp(bytes,"\x1bLMB",4));free(bytes);
            }
        }
    }
}

static void requests(void)
{
    const char *names[]={
        "maps/modules/smpgrid/v1/m/1536_1024_512.decl",
        "decltree/snapmodule/maps/modules/smpgrid/v1/m/1536_1024_512.decl",
        "decltree/snapModuleInfo/smpgrid/v1/c/512_768_384.decl",
        "generated/decls/snapmoduleinfo/smpgrid/v1/c/512_768_384.decl",
        "generated/decls/snapModuleInfo/smpgrid/v1/c/512_768_384.decl",
        "maps/modules/palettes/mega_blessed/smpgrid/v1/m/1536_1024_512.bmodel",
        "maps/modules/smpgrid/v1/m/1536_1024_512/_combo/world.bcm",
        "maps/modules/smpgrid/v1/m/1536_1024_512/1536_1024_512_wall_0.bmodel",
        "maps/modules/smpgrid/v1/c/512_768_384/512_768_384_single_surface_walls.bmodel",
        "smpgrid/v1/m/1536_1024_512/maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2.bcm",
        "maps/modules/smpgrid/v1/m/1536_1024_512/volume_flight_2.bcm",
        "maps/modules/smpgrid/v1/c/512_768_384/volume_flight_14.bcm",
        "maps/modules/smpgrid/v1/m/1536_1024_512/lightprobes/light_probe_1_compressed.bimage",
        "maps/modules/smpgrid/v1/m/1536_1024_512/1536_1024_512.aas_monster48",
        "maps/modules/smpgrid/v1/c/512_768_384/512_768_384.aas_monster128",
        "generated/maps/modules/smpgrid/v1/m/1536_1024_512/1536_1024_512.baas_monster48",
        "generated/maps/modules/smpgrid/v1/c/512_768_384/512_768_384.baas_monster96"
    };
    const char *sources[]={
        "maps/modules/ind_dlc/ind_totally_blank_room_4x.decl",
        "maps/modules/ind_dlc/ind_totally_blank_room_4x.decl",
        "generated/decls/snapmoduleinfo/classic/classic_blank_room.decl",
        "generated/decls/snapmoduleinfo/classic/classic_blank_room.decl",
        "generated/decls/snapmoduleinfo/classic/classic_blank_room.decl",
        "maps/modules/palettes/mega_blessed/ind_dlc/ind_totally_blank_room_4x.bmodel",
        "maps/modules/ind_dlc/ind_totally_blank_room_4x/_combo/world.bcm",
        "maps/modules/ind_dlc/ind_totally_blank_room_4x/ind_totally_blank_room_4x_wall_0.bmodel",
        "maps/modules/classic/classic_blank_room/classic_blank_room_single_surface_walls.bmodel",
        "maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2.bcm",
        "maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2.bcm",
        "maps/modules/classic/classic_blank_room/volume_flight_14.bcm",
        "maps/modules/ind_dlc/ind_totally_blank_room_4x/lightprobes/light_probe_1_compressed.bimage",
        "generated/maps/modules/ind_dlc/ind_totally_blank_room_4x/ind_totally_blank_room_4x.baas_monster48",
        "generated/maps/modules/classic/classic_blank_room/classic_blank_room.baas_monster128",
        "generated/maps/modules/ind_dlc/ind_totally_blank_room_4x/ind_totally_blank_room_4x.baas_monster48",
        "generated/maps/modules/classic/classic_blank_room/classic_blank_room.baas_monster96"
    };
    reader r={0};size_t bytes;unsigned char *out;unsigned i;
    for(i=0;i<sizeof names/sizeof names[0];++i){
        char *key = NULL, *again = NULL;
        assert(sh_grid_asset_canonical(names[i], &key) == 1 && key);
        assert(sh_grid_asset_canonical(key, &again) == 1 && again && !strcmp(key, again));
        assert(sh_grid_asset_open(key,read_source,release,&r,&out,&bytes)==-1);
        assert(!strcmp(r.requested,sources[i]));
        free(key); free(again);
        unsigned calls=r.calls;assert(sh_grid_asset_open(names[i],read_source,release,&r,&out,&bytes)==-1);
        assert(!out&&!bytes&&r.calls==calls+1);assert(!strcmp(r.requested,sources[i]));
    }
    binary_aliases();
    {const char *bad[]={"smpgrid/v1/m/1536_1024_512/../../door.bcm",
        "cooked/model/smpgrid/v1/m/1536_1024_512/models/maps/game/snapmaps/classic/connections/classic_blank_room_geo.bmodel",
        "generated/cm/smpgrid/v1/m/1536_1024_512/../floor.bcm",
        "generated/model/smpgrid/v1/c/512_768_384/models/maps/game/snapmaps/classic/connections/classic_blank_room_geo.bcm",
        "smpgrid/v1/m/1536_1024_512/models/snapmaps/door_frames/frame_01.lwo",
        "maps/modules/smpgrid/v1/m/1_1_1.decl","maps/modules/smpgrid/v1/m/1536_1024_512evil.decl",
        "smpgrid/v1/c/512_768_384/maps/modules/other/classic_blank_room_wall_0.bmodel",
        "smpgrid/v1/m/1536_1024_512/maps/modules/palettes/mega/other/ind_totally_blank_room_4x.bmodel",
        "smpgrid/v1/m/1536_1024_512/maps/modules/ind_dlc/ind_totally_blank_room_4x_extra/door.bcm",
        "maps/modules/smpgrid/v1/m/1536_1024_512/lightprobes/../../light_probe_1_compressed.bimage",
        "maps/modules/smpgrid/v1/m/1536_1024_512/lightprobes/light_probe_2_compressed.bimage",
        "maps/modules/smpgrid/v1/m/1536_1024_512/1536_1024_512.aas_monster48evil",
        "maps/modules/smpgrid/v1/m/1536_1024_512/1536_1024_512.aas_monster999",
        "generated/maps/modules/smpgrid/v1/m/1536_1024_512/1536_1024_512.baas_monster999",
        "generated/maps/modules/smpgrid/v1/m/1536_1024_512/a"};
        for(i=0;i<sizeof bad/sizeof bad[0];++i){unsigned calls=r.calls; char *key = NULL;
            assert(sh_grid_asset_canonical(bad[i], &key) == -1 && !key);
            assert(sh_grid_asset_open(bad[i],read_source,release,&r,&out,&bytes)==-1&&calls==r.calls);}}
    assert(!sh_grid_asset_open("maps/modules/classic/classic_blank_room.decl",read_source,release,&r,&out,&bytes));
    /* A flight volume is normally under maps/. A binary-derived spelling of
     * the old alias must still resolve to the same clip, never the default cube. */
    {sh_grid_size size={SH_GRID_MODERN,{1536,1024,512}};char alias[768],request[800];char *key=NULL;
        assert(sh_grid_resource_name(&size,"maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2",alias,sizeof alias));
        assert(!strncmp(alias,"maps/",5)&&!strchr(alias,'.'));
        snprintf(request,sizeof request,"%s.bcm",alias);
        assert(!strcmp(request,"maps/modules/smpgrid/v1/m/1536_1024_512/volume_flight_2.bcm"));
        assert(sh_grid_asset_canonical(request,&key)==1);free(key);
        assert(sh_grid_asset_open("generated/cm/smpgrid/v1/m/1536_1024_512/maps/modules/ind_dlc/"
            "ind_totally_blank_room_4x/volume_flight_2.bcm",read_source,release,&r,&out,&bytes)==-1);
        assert(!strcmp(r.requested,"maps/modules/ind_dlc/ind_totally_blank_room_4x/volume_flight_2.bcm"));}
}
/* A mod module whose unit is absent opens through a stand-in: every file the loader derives from its name is
 * the grid room's of its recorded size; its decl and catalog are not translated, and nothing else is. */
static int fake_standin(const char *logical,sh_grid_size *size)
{
    if(strcmp(logical,"mods/lv4modst/rooms/hall"))return 0;
    size->kind=SH_GRID_MODERN;size->xyz[0]=1024;size->xyz[1]=1024;size->xyz[2]=432;return 1;
}
static void standins(void)
{
    const char *names[]={
        "maps/modules/mods/lv4modst/rooms/hall/_combo/world.bcm",
        "maps/modules/mods/lv4modst/rooms/hall/hall_floor_collision.bcm",
        "maps/modules/mods/lv4modst/rooms/hall/hall_wall_0.bmodel",
        "maps/modules/mods/lv4modst/rooms/hall/lightprobes/light_probe_1_compressed.bimage",
        "generated/maps/modules/mods/lv4modst/rooms/hall/hall.baas_monster48",
        "maps/modules/palettes/mega_blessed/mods/lv4modst/rooms/hall.bmodel"
    };
    const char *rooms[]={
        "maps/modules/smpgrid/v1/m/1024_1024_432/_combo/world.bcm",
        "maps/modules/smpgrid/v1/m/1024_1024_432/1024_1024_432_floor_collision.bcm",
        "maps/modules/smpgrid/v1/m/1024_1024_432/1024_1024_432_wall_0.bmodel",
        "maps/modules/smpgrid/v1/m/1024_1024_432/lightprobes/light_probe_1_compressed.bimage",
        "generated/maps/modules/smpgrid/v1/m/1024_1024_432/1024_1024_432.baas_monster48",
        "maps/modules/palettes/mega_blessed/smpgrid/v1/m/1024_1024_432.bmodel"
    };
    const char *kept[]={
        "maps/modules/mods/lv4modst/rooms/hall.decl",               /* the cache's stand-in decl */
        "generated/decls/snapmoduleinfo/mods/lv4modst/rooms/hall.decl",
        "maps/modules/mods/lv4modst/rooms/other/_combo/world.bcm",   /* another module of the mod */
        "maps/modules/mods/othermod/rooms/hall/_combo/world.bcm"
    };
    reader r={0};size_t bytes;unsigned char *out;unsigned i;char room[768];
    assert(!sh_grid_asset_standin_name(names[0],room,sizeof room));   /* nothing bound: nothing stands in */
    sh_grid_asset_set_standins(fake_standin);
    for(i=0;i<sizeof names/sizeof names[0];++i){
        char *key=NULL,*want=NULL,sa[768],sb[768];
        assert(sh_grid_asset_standin_name(names[i],room,sizeof room)==1&&!strcmp(room,rooms[i]));
        assert(sh_grid_asset_canonical(names[i],&key)==1&&sh_grid_asset_canonical(rooms[i],&want)==1&&!strcmp(key,want));
        free(key);free(want);
        /* The same stock source is read as for the room itself. */
        (void)sh_grid_asset_open(names[i],read_source,release,&r,&out,&bytes);strcpy(sa,r.requested);
        (void)sh_grid_asset_open(rooms[i],read_source,release,&r,&out,&bytes);strcpy(sb,r.requested);
        assert(!strcmp(sa,sb));
    }
    for(i=0;i<sizeof kept/sizeof kept[0];++i)assert(!sh_grid_asset_standin_name(kept[i],room,sizeof room));
    sh_grid_asset_set_standins(NULL);
}
static int installed(const char *root,const char *classic,const char *modern)
{
    reader r={0};unsigned k,i,passed=0;const char kinds[]={'c','m'};
    const char *sizes[]={classic?classic:"512_768_384",modern?modern:"1536_1024_512"};r.root=root;
    for(k=0;k<2;++k){
        char requests[5][768];
        const char *floor_model=k ? "industrial_dlc/ind_big_blank_room_4x/ind_big_blank_room_4x_blueprint_floor_00"
                                  : "classic/connections/classic_blank_room_blueprint_floor_00";
        unsigned char *model=NULL;size_t model_n=0;
        for(i=0;i<2;i++){
            unsigned char *data;size_t bytes;char name[768];
            snprintf(name,sizeof name,"%s/model/smpgrid/v1/%c/%s/models/maps/game/snapmaps/%s.bmodel",
                     i?"generated":"cooked",kinds[k],sizes[k],floor_model);
            if(sh_grid_asset_open(name,read_source,release,&r,&data,&bytes)!=1){
                printf("REFUSED %s (source %s)\n",name,r.requested);return 1;
            }
            if(!i){model=data;model_n=bytes;}
            else{assert(model_n==bytes&&!memcmp(model,data,bytes));free(data);free(model);}
            ++passed;
        }
        snprintf(requests[0],768,"maps/modules/smpgrid/v1/%c/%s.decl",kinds[k],sizes[k]);
        snprintf(requests[1],768,"decltree/snapModuleInfo/smpgrid/v1/%c/%s.decl",kinds[k],sizes[k]);
        snprintf(requests[2],768,"maps/modules/palettes/mega_blessed/smpgrid/v1/%c/%s.bmodel",kinds[k],sizes[k]);
        snprintf(requests[3],768,"maps/modules/smpgrid/v1/%c/%s/_combo/world.bcm",kinds[k],sizes[k]);
        snprintf(requests[4],768,"maps/modules/smpgrid/v1/%c/%s/%s_floor_collision.bcm",kinds[k],sizes[k],sizes[k]);
        for(i=0;i<5;++i){unsigned char *data;size_t bytes;
            int status=sh_grid_asset_open(requests[i],read_source,release,&r,&data,&bytes);
            if(status!=1){printf("REFUSED %s (source %s)\n",requests[i],r.requested);return 1;}
            assert(data&&bytes);free(data);++passed;}
        {sh_grid_size size={k==0?SH_GRID_CLASSIC:SH_GRID_MODERN,{16384,16384,16384}};
            sh_grid_builtin_light lights[16];size_t n=0,bytes;unsigned char *source;char name[160];
            snprintf(name,sizeof name,"%s.decl",sh_grid_stock_name(size.kind));
            source=read_source(&r,name,&bytes);assert(source);
            assert(sh_grid_decl_lights(&size,(const char*)source,bytes,lights,16,&n));
            /* Classic: one dynamic point. Modern: probe, five static points, dynamic point. */
            assert(n==(k==0?1u:7u));
            for(i=0;i<n;++i){assert(lights[i].origin[2]>7000&&lights[i].radius[0]>4000);
                if(k==1&&!strcmp(lights[i].inherit,"snapmaps/light/dynamic_point")){
                    assert(lights[i].visible_range>40000&&lights[i].shadow_range>24000);
                    assert(lights[i].origin[2]+lights[i].center[2]>15900);}}
            release(&r,source);
        }
        {const char *suffix[]={"wall_0","wall_1","wall_2","wall_3","single_surface_walls","walls_floor"};
            for(i=0;i<sizeof suffix/sizeof suffix[0];++i){unsigned char *data;size_t bytes;char name[768];
                snprintf(name,sizeof name,"maps/modules/smpgrid/v1/%c/%s/%s_%s.bmodel",kinds[k],sizes[k],sizes[k],suffix[i]);
                if(sh_grid_asset_open(name,read_source,release,&r,&data,&bytes)!=1){printf("REFUSED %s\n",name);return 1;}
                free(data);++passed;
            }
        }
        {unsigned char *decl;size_t decl_bytes;
            /* The generated room names each flight volume's collision as its own file and the served model is
             * centered on the entity's origin, whose box the engine takes from the model's size alone. */
            assert(sh_grid_asset_open(requests[0],read_source,release,&r,&decl,&decl_bytes)==1);
            for(i=2;i<=(k==0?14u:7u);++i){unsigned char *data,*same;size_t bytes,again;char name[768],word[200];
                float bounds[6];unsigned a;
                if(k==0&&i==7)continue;
                snprintf(word,sizeof word,"maps/modules/smpgrid/v1/%c/%s/volume_flight_%u\\\"",kinds[k],sizes[k],i);
                {unsigned found=0;size_t at,len=strlen(word);
                    for(at=0;at+len<=decl_bytes;++at)if(!memcmp(decl+at,word,len))++found;
                    if(found!=2){printf("REFUSED %s names volume_flight_%u %u times\n",requests[0],i,found);return 1;}}
                snprintf(name,sizeof name,"maps/modules/smpgrid/v1/%c/%s/volume_flight_%u.bcm",kinds[k],sizes[k],i);
                if(sh_grid_asset_open(name,read_source,release,&r,&data,&bytes)!=1){printf("REFUSED %s\n",name);return 1;}
                assert(sh_grid_bcm_bounds(data,bytes,bounds));
                for(a=0;a<3;++a)assert(bounds[a+3]>bounds[a]&&bounds[a]+bounds[a+3]<.05f&&bounds[a]+bounds[a+3]>-.05f);
                snprintf(name,sizeof name,"smpgrid/v1/%c/%s/%s/volume_flight_%u.bcm",kinds[k],sizes[k],
                    sh_grid_stock_name(k==0?SH_GRID_CLASSIC:SH_GRID_MODERN),i);
                assert(sh_grid_asset_open(name,read_source,release,&r,&same,&again)==1);
                assert(again==bytes&&!memcmp(same,data,bytes));
                free(same);free(data);++passed;
            }
            free(decl);
        }
        {unsigned agents[3]={48,96,128};
            for(i=0;i<3;i++){unsigned char *data;size_t bytes;char name[768];
                snprintf(name,sizeof name,"generated/maps/modules/smpgrid/v1/%c/%s/%s.baas_monster%u",kinds[k],sizes[k],sizes[k],agents[i]);
                assert(sh_grid_asset_open(name,read_source,release,&r,&data,&bytes)==1);
                assert(bytes>4&&!memcmp(data,"2SAA",4));free(data);++passed;
            }
        }
    }
    assert(r.calls==r.releases);printf("%u installed module, catalog, shell and flight resources transformed\n",passed);return 0;
}
int main(int argc,char **argv)
{requests();standins();if(argc==2||argc==4)return installed(argv[1],argc==4?argv[2]:NULL,argc==4?argv[3]:NULL);puts("grid_room_asset_test: passed");return 0;}
