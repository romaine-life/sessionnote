// sessionnote's records, generated as every app's are (ix/language's lang_gen_records, kb
// ix-golden-paths-not-acls): their definition embedded here, written into out/gen/.../records/:
// records.h holds the type, its declaration on the house's log and its typed functions;
// records.inc the descriptors and the functions, included by src/sessionnote.c alone.
#include "language/generate.h"

static const unsigned char records_proto[] = {
#embed "records/records.proto"
};

int main(int argc, char **argv) {
    static const struct lang_gen_source files[] = {{"records.proto", records_proto, sizeof records_proto}};
    return lang_gen_records(argc, argv, files, 1, "sessionnote", "sessionnote_rec_", "sessionnote");
}
