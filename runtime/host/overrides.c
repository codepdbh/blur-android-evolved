/* Blur.exe manual overrides: guest VAs whose bodies are replaced by native C.
 * Every entry must be justified by assembly and a failing run; none yet. */
#include "nfs_runtime.h"
#include "recomp_types.h"
nfs_override_fn nfs_override_lookup(uint32_t va) { (void)va; return 0; }
int nfs_override_count(void) { return 0; }
