# Minimal Expat component (freestanding configuration), vendored from the
# FreeInkBook third_party copy used by lenmory_y1. Used by the FB2 normalizer.
idf_component_register(
    SRCS
        "xmlparse.c"
        "xmlrole.c"
        "xmltok.c"
    INCLUDE_DIRS "."
)

target_compile_definitions(${COMPONENT_LIB} PRIVATE XML_STATIC HAVE_EXPAT_CONFIG_H=0)
