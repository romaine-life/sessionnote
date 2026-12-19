// sessionnote's save, generated as every app's is (ix/language's lang_gen_save): its definition
// embedded here, written into out/gen/.../save/, included by src/sessionnote.c alone.
#include "language/generate.h"

static const unsigned char save_proto[] = {
#embed "save/save.proto"
};

int main(int argc, char **argv) {
    static const struct lang_gen_source files[] = {{"save.proto", save_proto, sizeof save_proto}};
    return lang_gen_save(argc, argv, files, 1, "sessionnote", "sessionnote_saved_");
}
