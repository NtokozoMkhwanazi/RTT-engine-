#pragma once
/**
 * Sparse texture storage helpers -- OpenGL backend only.
 *
 * Backed by GL_ARB_sparse_texture + GL_AMD_sparse_texture / GL_ARB_sparse_texture2
 * (glTextureStorageSparseAMD + glTexPageCommitmentARB). Kept in its own header
 * instead of RHI.h so the cross-API interface header stays free of GL types.
 *
 * Capability MUST be probed at runtime: both entry points are NULL when the
 * driver does not expose the extension, and glad.h's `#define GL_ARB_sparse_*`
 * macros are compile-time constants that say nothing about the actual driver.
 */
#include <glad/glad.h>

namespace RHI {

// Allocate GL_R32F level-0 storage for `tex` out of the driver's sparse
// (virtual) page pool and commit every page covering the level, so the texture
// is fully usable straight away. `tex` must be a live texture object with no
// storage yet (it is NOT created here). The caller keeps ownership.
//
// glTextureStorageSparseAMD is the DSA form and takes the texture id;
// glTexPageCommitmentARB is the non-DSA form and commits to whatever is bound,
// so this helper saves/restores GL_TEXTURE_BINDING_2D itself.
//
// Returns true only when the texture is on sparse storage AND fully committed.
//
// On false the caller must NOT reuse `tex` for a dense retry: a mid-way failure
// can leave sparse storage established (and glTextureStorage2D then raises
// GL_INVALID_OPERATION). Delete and recreate the texture object instead. On a
// driver without sparse support this returns false before touching any storage,
// so that recreate is cheap and always correct -- which makes Mesa/llvmpipe and
// every pre-2016 GL the normal fallback path.
bool glTexStorage2DSparseAMD(GLuint tex, int w, int h, GLenum internalFormat,
                             GLbitfield flags);

} // namespace RHI
