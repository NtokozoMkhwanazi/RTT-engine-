#pragma once
// ============================================================================
// Shared skeleton-debug traversal.
//
// One place resolves bone indices from the AssimpNodeData tree (with the
// name-lookup fallback) and reports each bone in model/world space. Both the
// editor overlay (editor/ui.cpp) and the engine loop debug lines (test.cpp)
// use this, so the two views cannot drift apart again.
// ============================================================================

#include "boneSystem/Skeleton.h"
#include "animationSystem/AnimationTypes.h"

#include <glm/glm.hpp>
#include <functional>
#include <vector>

namespace SkeletonDebug {

struct BoneVisit {
    int boneIndex = -1;
    int parentBone = -1;
    int depth = 0;
    bool isRoot = false;
    glm::vec3 worldPos{0.0f};
    glm::mat4 worldMatrix{1.0f};
};

using BoneVisitor = std::function<void(const BoneVisit&)>;

// `bones` must be MODEL-SPACE bone transforms (Animator::globalBoneMatrices),
// not skinning matrices (those include the inverse bind offset).
inline void ForEachBone(const Skeleton* skeleton,
                        const std::vector<glm::mat4>& bones,
                        const glm::mat4& modelMatrix,
                        const BoneVisitor& visitor) {
    if (!skeleton || bones.empty()) return;

    std::function<void(const AssimpNodeData&, int, int)> walk =
        [&](const AssimpNodeData& node, int parentBone, int depth) {
            int bi = node.boneIndex;
            if ((bi < 0 || bi >= static_cast<int>(bones.size())) && !node.name.empty())
                bi = skeleton->GetBoneIndex(node.name);
            if (bi >= 0 && bi < static_cast<int>(bones.size())) {
                BoneVisit v;
                v.boneIndex = bi;
                v.parentBone = parentBone;
                v.depth = depth;
                v.isRoot = (bi == skeleton->rootBoneIndex);
                v.worldMatrix = modelMatrix * bones[static_cast<size_t>(bi)];
                v.worldPos = glm::vec3(v.worldMatrix * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
                visitor(v);
                for (const auto& child : node.children) walk(child, bi, depth + 1);
            } else {
                for (const auto& child : node.children) walk(child, parentBone, depth + 1);
            }
        };
    walk(skeleton->rootNode, -1, 0);
}

} // namespace SkeletonDebug
