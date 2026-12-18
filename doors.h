// ix/sessionnote's doors (kb ix-doors-declared-in-c-generated-at-build; ix/decl's decl_doors.h): what it reaches
// outside ix. The build makes the only code that calls it (<sessionnote_doors.h>), and ix.exe says it in its record.
#define SESSIONNOTE_DOORS(IN, OUT, KEEPS)                                                                          \
    OUT(session_index, "https://session-index.home.romaine.life", DECL_DOOR_BY_OPENBAO | DECL_DOOR_BOOTSTRAP,      \
        "session-index: a note of the files a writer just wrote to the NAS's shares, so it reads them again; "     \
        "until its records are born into ix")                                                                      \
    KEEPS(outbox, disk, "the notes not sent yet, kept as files until session-index accepts them")
