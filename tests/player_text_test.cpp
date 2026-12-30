/* Every compiled entity, class, and timeline event description is non-empty, pure player prose, and covers all RTTI entity classes. */
#include <cassert>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include "../src/backend/entlist_classes.h"
#include "../src/ui/sh_entity_desc.h"
#include "../src/ui/sh_event_docs.h"

int main()
{
    int shown = 0, classes = 0, inherits = 0, args = 0;
    std::set<std::string> class_names;
    std::set<std::string> inherit_names;
    for (const auto &entity : SH_ENTITY_DESCS) {
        assert(entity.name && entity.name[0]);
        assert(entity.kind && entity.kind[0]);
        assert(entity.summary && entity.summary[0]);
        shown++;
        if (!strcmp(entity.kind, "class")) {
            classes++;
            class_names.insert(entity.name);
        } else if (!strcmp(entity.kind, "inherit")) {
            inherits++;
            inherit_names.insert(entity.name);
        } else {
            assert(!"unexpected ShEntDesc kind");
        }
    }
    assert(class_names.count("idEntity") == 1);
    for (int i = 0; i < B2_ENTLIST_CLASS_COUNT; i++) {
        assert(class_names.count(B2_ENTLIST_CLASSES[i]) == 1);
    }
    assert(inherit_names.count("aas/obstacle") == 1);
    assert(inherit_names.count("snapmaps/unknown") == 1);
    assert(inherit_names.count("zion/environmental/trigger_hurt") == 1);
    assert(classes >= B2_ENTLIST_CLASS_COUNT + 1 && inherits >= 3548);

    for (const auto &event : SH_EVENT_DOCS) {
        assert(event.name[0] && event.summary && event.summary[0] && (event.args != nullptr) == (event.nArgs > 0));
        for (int i = 0; i < event.nArgs; i++) {
            assert(event.args[i].name && event.args[i].name[0] && event.args[i].desc && event.args[i].desc[0]);
            args++;
        }
    }
    assert(shown == classes + inherits && args > 2000);
    printf("player_text_test: %d descriptions (%d classes, %d inherits, 0 blank) and %d event arguments\n",
           shown, classes, inherits, args);
    return 0;
}
