#include "Hooks.h"
#include "MapResourceOverride.h"
#include "WorldspaceOverride.h"

namespace WMS::MapResourceOverride
{
    namespace
    {
        // MinHook stores a callable copy of each native function here.
        // Both map resource loaders accept an output-slot pointer, the terrain node, its LOD level and tile coordinates.
        // Their result is a 32-bit status.
        namespace Trampoline
        {
            using LoadMapResource_t = std::uint32_t (*)(void**, RE::BGSTerrainNode*, std::uint32_t, std::int16_t, std::int16_t);
            LoadMapResource_t loadTerrainChunk = nullptr;
            LoadMapResource_t loadDistantObjectBlock = nullptr;

            // The loading-mode selector takes no arguments and returns a Boolean.
            // Native ALWAYS returns false, so the queued branch is dormant in every supported executable.
            using UseQueuedLoading_t = bool(*)();
            UseQueuedLoading_t useQueuedLoading = nullptr;
        }

        // Arm the override only on the thread entering a selected-world resource loader.
        // A menu session alone cannot distinguish unrelated mesh or texture requests.
        thread_local bool queueNextResource = false;

        // Only the loader's first loading-mode decision is overridden.
        // Nested resource loads retain vanilla behavior.
        struct QueuedLoadingScope
        {
            // Preserve an enclosing scope, including whether its override was already consumed.
            bool previous;

            explicit QueuedLoadingScope(bool enable) : previous(queueNextResource)
            {
                // A non-selected loader explicitly disables any enclosing override.
                queueNextResource = enable;
            }

            ~QueuedLoadingScope()
            {
                // Restore the previous state even if the loader returns early.
                queueNextResource = previous;
            }
        };

        // Our selection can remain set outside map opening and closing,
        // so check the actual menu state and the worldspace that owns this particular resource node.
        bool IsSelectedMapResource(const RE::BGSTerrainNode* node)
        {
            const auto* selected = WorldspaceOverride::GetSelectedMapWorldspace();
            auto* ui = RE::UI::GetSingleton();
            if (!selected || !ui || !ui->IsMenuOpen(RE::MapMenu::MENU_NAME) || !node) return false;

            // CommonLib exposes the native node's owning terrain manager and worldspace.
            return node->manager && node->manager->worldSpace == selected;
        }

        // Vanilla returns false on every supported runtime.
        // Other callers use this same selector for general mesh and texture loading, so preserve their answer.
        bool UseQueuedLoadingHook()
        {
            if (queueNextResource) {
                // Consume the override before the original loader queues its work.
                // That loader may process other resource tasks on this same thread while waiting.
                queueNextResource = false;
                return true;
            } else {
                // No armed scope: leave the game's loading decision unchanged.
                return Trampoline::useQueuedLoading(); // A.K.A. vanilla's always-false return.
            }
        }

        // Scope the terrain loader's first selector call.
        // Then let native code perform all resource allocation, queuing, waiting and reference management.
        std::uint32_t LoadTerrainChunkHook(void** output, RE::BGSTerrainNode* node, std::uint32_t level, std::int16_t x, std::int16_t y)
        {
            QueuedLoadingScope scope(IsSelectedMapResource(node));
            return Trampoline::loadTerrainChunk(output, node, level, x, y);
        }

        // Object LOD uses the same selector and call contract, but its own native loader.
        std::uint32_t LoadDistantObjectBlockHook(void** output, RE::BGSTerrainNode* node, std::uint32_t level, std::int16_t x, std::int16_t y)
        {
            QueuedLoadingScope scope(IsSelectedMapResource(node));
            return Trampoline::loadDistantObjectBlock(output, node, level, x, y);
        }
    }

    bool CreateHooks()
    {
        // Prepare the selector first, then the two loaders.
        // The plugin entry point enables all hooks together and resets them if any creation fails.
        // VariantID resolves the first two values as SE and AE Address Library IDs and the third value as a VR executable-relative offset.
        // The selector and object loader are not yet mapped in VR Address Library.
        // The terrain loader is mapped in VR Address Library 0.312.0 and newer verified releases.

        if (!Hooks::Create(
            "UseQueuedLoading",
            REL::VariantID(68460, 69813, 0xC890D0),
            UseQueuedLoadingHook,
            Trampoline::useQueuedLoading
        )) return false;

        if (!Hooks::Create(
            "BGSTerrainChunk::Load",
            REL::RelocationID(30931, 31734),
            LoadTerrainChunkHook,
            Trampoline::loadTerrainChunk
        )) return false;

        return Hooks::Create(
            "BGSDistantObjectBlock::Load",
            REL::VariantID(30736, 31574, 0x4B1260),
            LoadDistantObjectBlockHook,
            Trampoline::loadDistantObjectBlock
        );
    }
}
