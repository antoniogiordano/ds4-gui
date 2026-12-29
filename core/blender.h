/* Blender for the 3D sessions: a window the user can watch, driven through its
 * MCP server (mcp-for-blender). It starts at the first call and is started
 * again if closed. Both programs are locked in: Blender can read the project
 * and nothing else of the user, writes only to a temporary folder, and cannot
 * reach the network or start programs; the server can only reach Blender. */
#ifndef BLENDER_H
#define BLENDER_H
#include <stdatomic.h>
#include "util.h"

bool blender_ready(char err[ERR_MAX]);         /* everything needed is installed */
typedef enum { FILE_STL, FILE_BLEND, FILE_GLB, FILE_OBJ, FILE_MTL, FILE_KINDS } model_file_kind; /* the .mtl has the colors of the .obj */
extern const char *const model_file_ext[FILE_KINDS];
/* script is a full path. view NULL builds the model: files has a bit for each
 * kind wanted, and result is an array of FILE_KINDS, empty where there is none.
 * Otherwise result is one PNG of that view, or of four with "all".
 * report says what was built, or what went wrong. */
bool blender_run(const char *root, const char *script, const char *view, unsigned files, atomic_bool *stop, buf *report, buf *result);
bool blender_code(const char *root, const char *code, atomic_bool *stop, buf *report); /* Python in the open scene */
void blender_close(void);
#endif
