#include "Hooks.h"
#include "MapMarkerOverride.h"
#include "WorldspaceOverride.h"

namespace WMS::MapMarkerOverride
{
    namespace
    {
        // Vanilla's marker helpers call one another synchronously.
        // Keeping this state thread-local, prevents one marker rebuild from affecting another thread.
        thread_local RE::BSTArray<RE::ObjectRefHandle> selectedMapMarkerHandles;
        thread_local bool suppressActualWorldMarkers = false;

        namespace Trampoline
        {
            // Skyrim's native function to add the player's current location marker to the map.
            // It takes a pointer to the destination array and a pointer to the player's marker position.
            using AddCurrentLocationMarker_t = void (*)(RE::BSTArray<RE::MapMenuMarker>*, RE::NiPoint3*);
            AddCurrentLocationMarker_t addCurrentLocationMarker = nullptr;

            // VR also passes the player's marker rotation. Preserve it on native maps.
            using AddCurrentLocationMarkerVR_t = void (*)(RE::BSTArray<RE::MapMenuMarker>*, RE::NiPoint3*, RE::NiPoint3*);
            AddCurrentLocationMarkerVR_t addCurrentLocationMarkerVR = nullptr;

            // Skyrim's native functions to add ordinary markers from handles to the map.
            // AE's helper processes one handle; its caller owns the loop.
            using AddMarkerFromHandleAE_t = std::uint64_t (*)(RE::BSTArray<RE::MapMenuMarker>**, RE::ObjectRefHandle*);
            AddMarkerFromHandleAE_t addMarkerFromHandleAE = nullptr;

            // SE and VR receive the complete handle array and own the loop themselves.
            using AddMarkersFromHandlesSE_t = std::uint64_t (*)(RE::BSTArray<RE::ObjectRefHandle>*, RE::BSTArray<RE::MapMenuMarker>**);
            AddMarkersFromHandlesSE_t addMarkersFromHandlesSE = nullptr;
        }

        namespace Native
        {
            // Skyrim's native function to collect map marker handles from a worldspace.
            // Takes the worldspace to collect from, a pointer to the destination array, and a boolean to include hidden markers.
            using CollectMapMarkerHandles_t = void (*)(RE::TESWorldSpace*, RE::BSTArray<RE::ObjectRefHandle>*, bool);
            static REL::Relocation<CollectMapMarkerHandles_t> collectMapMarkerHandles{};
        }

        std::size_t AppendSelectedMapMarkers(RE::BSTArray<RE::MapMenuMarker>* mapMarkers)
        {
            const auto markerCountBefore = mapMarkers->size();
            auto* destination = mapMarkers;

            if (!REL::Module::IsAE()) {
                Trampoline::addMarkersFromHandlesSE(std::addressof(selectedMapMarkerHandles), std::addressof(destination));
            } else {
                for (auto& handle : selectedMapMarkerHandles) {
                    Trampoline::addMarkerFromHandleAE(std::addressof(destination), std::addressof(handle));
                }
            }

            return mapMarkers->size() - markerCountBefore;
        }

        // Shared implementation for the flat and VR current-location detours.
        // Vanilla calls these immediately before processing the player's currentMapMarkers array.
        // For a remote map, append markers collected from the selected worldspace, and omit the player's location marker.
        void AddCurrentLocationMarker(RE::BSTArray<RE::MapMenuMarker>* mapMarkers, RE::NiPoint3* playerMarkerPosition, RE::NiPoint3* playerMarkerRotation)
        {
            suppressActualWorldMarkers = false;

            auto* selectedWorldspace = WorldspaceOverride::GetSelectedMapWorldspace();

			// If we're not processing a remote map, call the original function to add the player's current location marker.
            if (!selectedWorldspace) {
                if (REL::Module::IsVR()) {
                    Trampoline::addCurrentLocationMarkerVR(mapMarkers, playerMarkerPosition, playerMarkerRotation);
                } else {
                    Trampoline::addCurrentLocationMarker(mapMarkers, playerMarkerPosition);
                }
                return;
            }

            if (!mapMarkers) return;

			// Collect all map marker handles from the selected worldspace.
			selectedMapMarkerHandles.clear();
            Native::collectMapMarkerHandles(selectedWorldspace, std::addressof(selectedMapMarkerHandles), false);

            // Append the selected handles through this runtime's original ordinary-marker pipeline.
            const auto markersAdded = AppendSelectedMapMarkers(mapMarkers);

            suppressActualWorldMarkers = true;

            SKSE::log::debug(
                "Remote map {:08X}: omitted current location; collected {} handles and added {} markers.",
                selectedWorldspace->GetFormID(), selectedMapMarkerHandles.size(), markersAdded
            );
        }

        // Preserve each runtime's native argument list at the detour boundary.
        void AddCurrentLocationMarkerHook(RE::BSTArray<RE::MapMenuMarker>* mapMarkers, RE::NiPoint3* playerMarkerPosition)
        {
            AddCurrentLocationMarker(mapMarkers, playerMarkerPosition, nullptr);
        }

        void AddCurrentLocationMarkerVRHook(RE::BSTArray<RE::MapMenuMarker>* mapMarkers, RE::NiPoint3* playerMarkerPosition, RE::NiPoint3* playerMarkerRotation)
        {
            AddCurrentLocationMarker(mapMarkers, playerMarkerPosition, playerMarkerRotation);
        }

        // AE detour for vanilla's AddMarkerFromHandle.
        // Returning zero tells AE's caller-owned currentMapMarkers loop to stop.
        // The selected markers were already appended by AddCurrentLocationMarkerHook.
        std::uint64_t AddMarkerFromHandleAEHook(RE::BSTArray<RE::MapMenuMarker>** destination, RE::ObjectRefHandle* handle)
        {
            if (suppressActualWorldMarkers) {
                suppressActualWorldMarkers = false;
                return 0;
            } else {
                return Trampoline::addMarkerFromHandleAE(destination, handle);
            }
        }

        // SE and VR call this helper once with the entire actual-world handle array.
        // The selected array was already processed above, so suppress that one complete vanilla pass.
        std::uint64_t AddMarkersFromHandlesSEHook(RE::BSTArray<RE::ObjectRefHandle>* handles, RE::BSTArray<RE::MapMenuMarker>** destination)
        {
            if (suppressActualWorldMarkers) {
                suppressActualWorldMarkers = false;
                return 1;
            } else {
                return Trampoline::addMarkersFromHandlesSE(handles, destination);
            }
        }
    }

    // Resolve native functions called directly by the marker overrides.
    void ResolveNativeFunctions()
    {
        Native::collectMapMarkerHandles = REL::RelocationID(20089, 20536);
    }

    // Creates the ordinary world-marker detours in a disabled state.
    bool CreateHooks()
    {
        if (REL::Module::IsVR()) {
            if (!Hooks::Create(
                "AddCurrentLocationMarkerVR",
                REL::ID(52184),
                AddCurrentLocationMarkerVRHook,
                Trampoline::addCurrentLocationMarkerVR
            )) return false;
        } else if (!Hooks::Create(
            "AddCurrentLocationMarker",
            REL::RelocationID(52184, 53076),
            AddCurrentLocationMarkerHook,
            Trampoline::addCurrentLocationMarker
        )) return false;

        if (!REL::Module::IsAE()) {
            return Hooks::Create(
                "AddMarkersFromHandles",
                REL::ID(52235),
                AddMarkersFromHandlesSEHook,
                Trampoline::addMarkersFromHandlesSE
            );
        } else {
            return Hooks::Create(
                "AddMarkerFromHandle",
                REL::ID(53126),
                AddMarkerFromHandleAEHook,
                Trampoline::addMarkerFromHandleAE
            );
        }
    }
}
