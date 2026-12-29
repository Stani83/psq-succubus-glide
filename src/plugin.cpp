// PSQGlide — SKSE plugin for "PSQ Succubus Double Jump" (succubus glide on held Jump).
// Copyright (C) 2026 Stani83. GPL-3.0-or-later (see LICENSE).
//
// While the Papyrus script has glide switched on (PSQDJ_Native.SetGlide(true, maxFall)) and the player is
// not standing on ground, every frame before the player update:
//   * the character controller's fall timer is cleared and the fall start height moved to the current height
//     (the engine otherwise "lands" a slowly falling actor mid-air every ~6 s -> running animation in the air;
//     same technique as Wingflight's clearFall, github.com/RoVerehr/Wingflight, GPL-3.0-or-later);
//   * the downward speed is capped at maxFall (Skyrim units/s) -> a real parachute-like descent, native gravity;
//   * v1.1: the player's single-play fall clip (MT_JumpFall...) is held before its end-relative JumpLand trigger.
//     That trigger (~6 s into the fall) is what lands a slowly falling actor mid-air (running animation in the air).
//     Same technique as Wingflight's held-glide clip guard (src/glide_clip.cpp, GPL-3.0-or-later).
//   * v1.2: if the glide goes on while the animation graph is NOT in a jump state (brushed a ledge / slid off a slope),
//     JumpFall is sent to the graph. The engine sends it from the fall timer, which this plugin keeps at zero,
//     so the player would keep the running animation in the air until the ground.
//   * v1.2.1: crash fix - the character controller is fetched again after the original player update
//     (a race switch replaces it there; the stale pointer ended in a pure virtual call -> abort).
// Papyrus API (script PSQDJ_Native, all global native):
//   Function SetGlide(Bool abOn, Float afMaxFallSpeed)
//   Bool Function IsSupported()          ; player controller stands on ground (surface normal z > 0.45)
//   Float Function GetVerticalSpeed()    ; Skyrim units/s, negative = falling
//   Int Function GetVersion()

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <string_view>

namespace
{
	constexpr int kVersion = 3;

	std::atomic<bool>  g_glide{ false };
	std::atomic<float> g_maxFall{ 50.0f };      // Skyrim units/s
	std::atomic<bool>  g_supported{ true };
	std::atomic<float> g_vz{ 0.0f };            // Skyrim units/s
	std::atomic<bool>  g_loggedFirstGlide{ false };

	bool PhysicalSupported(RE::bhkCharacterController* a_controller)
	{
		return a_controller &&
		       a_controller->surfaceInfo.supportedState == RE::hkpSurfaceInfo::SupportedState::kSupported &&
		       a_controller->surfaceInfo.surfaceNormal.quad.m128_f32[2] > 0.45f;
	}

	void ApplyGlide(RE::bhkCharacterController* a_controller)
	{
		RE::hkVector4 position;
		a_controller->GetPositionImpl(position, false);
		a_controller->fallTime = 0.0f;
		// Controller position is in Havok units; fallStartHeight is in Skyrim units.
		a_controller->fallStartHeight = position.quad.m128_f32[2] * RE::bhkWorld::GetWorldScaleInverse();

		RE::hkVector4 velocity;
		a_controller->GetLinearVelocityImpl(velocity);
		const float limit = g_maxFall.load() * RE::bhkWorld::GetWorldScale();  // Havok units/s
		if (velocity.quad.m128_f32[2] < -limit) {
			velocity.quad.m128_f32[2] = -limit;
			a_controller->SetLinearVelocityImpl(velocity);
		}
	}


	// ---- held fall clip (v1.1) ----
	std::array<std::atomic<const RE::hkbCharacter*>, 8> g_characters{};
	std::atomic<bool> g_loggedClip{ false };

	bool TimedFallClip(std::string_view a_name)
	{
		return a_name == "MT_JumpFall" || a_name == "MT_JumpFall.hkx" || a_name == "MT_JumpFallRight.hkx" ||
		       a_name == "MT_JumpFallBack" || a_name == "MT_JumpFallLeft.hkx" || a_name == "Levitate_JumpFall" ||
		       a_name == "Levitate_JumpFall.hkx";
	}

	float ClipStep(float a_dt, float a_time, float a_duration, float a_speed, float a_eventOffset)
	{
		if (!std::isfinite(a_dt) || a_dt <= 0 || !std::isfinite(a_time) || a_time < 0 || !std::isfinite(a_duration) ||
			a_duration <= 0 || !std::isfinite(a_speed) || a_speed <= 0) {
			return a_dt;
		}
		const float stop = a_duration + a_eventOffset - 0.15f;
		if (stop <= 0) {
			return a_dt;
		}
		if (a_time >= stop) {
			return 0;
		}
		return (std::min)(a_dt, (stop - a_time) / (std::max)(a_speed, 1.0f));
	}

	void SetClipGuard(RE::PlayerCharacter* a_player, bool a_enabled)
	{
		if (!a_enabled || !a_player) {
			for (auto& c : g_characters) c = nullptr;
			return;
		}
		RE::BSTSmartPointer<RE::BSAnimationGraphManager> manager;
		if (!a_player->GetAnimationGraphManager(manager) || !manager) {
			for (auto& c : g_characters) c = nullptr;
			return;
		}
		RE::BSSpinLockGuard lock(manager->GetRuntimeData().updateLock);
		std::size_t i = 0;
		for (const auto& graph : manager->graphs) {
			if (graph && graph->holder == a_player && i < g_characters.size()) {
				g_characters[i++] = &graph->characterInstance;
			}
		}
		while (i < g_characters.size()) g_characters[i++] = nullptr;
	}

	struct ClipUpdate
	{
		static void thunk(RE::hkbClipGenerator* a_clip, const RE::hkbContext& a_context, float a_dt)
		{
			bool selected = false;
			if (a_context.character) {
				for (auto& c : g_characters) {
					if (c.load() == a_context.character) {
						selected = true;
						break;
					}
				}
			}
			if (selected && a_clip && a_clip->name.c_str() && TimedFallClip(a_clip->name.c_str()) &&
				a_clip->mode == RE::hkbClipGenerator::kModeSinglePlay && a_clip->binding && a_clip->binding->animation &&
				a_clip->triggers && a_context.behavior && a_context.behavior->data && a_context.behavior->data->stringData) {
				const auto& names = a_context.behavior->data->stringData->eventNames;
				for (const auto& trigger : a_clip->triggers->triggers) {
					const auto id = trigger.event.id;
					if (!trigger.relativeToEndOfClip || trigger.isAnnotation || std::abs(trigger.localTime + 0.1f) > 0.001f ||
						static_cast<std::uint32_t>(id) >= static_cast<std::uint32_t>(names.size()) || !names[id].c_str()) {
						continue;
					}
					const std::string_view event = names[id].c_str();
					if (event != "JumpLand" && event != "JumpLandDirectional") {
						continue;
					}
					const float duration = a_clip->binding->animation->duration - a_clip->cropStartAmountLocalTime -
					                       a_clip->cropEndAmountLocalTime;
					const float step = ClipStep(a_dt, a_clip->localTime, duration, a_clip->playbackSpeed, trigger.localTime);
					if (step < a_dt && !g_loggedClip.exchange(true)) {
						SKSE::log::info("holding fall clip {} at {:.2f}/{:.2f} s (before its JumpLand trigger)",
							a_clip->name.c_str(), a_clip->localTime, duration);
					}
					a_dt = step;
					break;
				}
			}
			original(a_clip, a_context, a_dt);
		}
		static inline REL::Relocation<decltype(thunk)> original;
	};

	// ---- fall pose recovery (v1.2), main thread only ----
	constexpr float kAirDelay = 0.10f;    // s without ground before the graph is corrected
	constexpr float kRetryDelay = 0.40f;  // s between attempts
	constexpr int   kMaxAttempts = 4;     // per airborne period in a non-jump state
	float g_airTime{ 0.0f };
	float g_retryTime{ 0.0f };
	int   g_attempts{ 0 };
	int   g_loggedFixes{ 0 };

	void ResetFallPose()
	{
		g_airTime = 0.0f;
		g_retryTime = 0.0f;
		g_attempts = 0;
	}

	void KeepFallPose(RE::PlayerCharacter* a_player, float a_delta)
	{
		if (!std::isfinite(a_delta) || a_delta <= 0.0f) {
			return;
		}
		g_airTime += a_delta;
		g_retryTime -= a_delta;
		bool inJump = false;
		if (!a_player->GetGraphVariableBool("bInJumpState", inJump)) {
			return;
		}
		if (inJump) {
			if (g_attempts > 0 && g_loggedFixes < 50) {
				SKSE::log::info("graph is back in the fall state after {} JumpFall", g_attempts);
			}
			g_attempts = 0;
			g_retryTime = 0.0f;
			return;
		}
		if (g_airTime < kAirDelay || g_retryTime > 0.0f || g_attempts >= kMaxAttempts || g_vz.load() > -20.0f) {
			return;
		}
		const bool accepted = a_player->NotifyAnimationGraph("JumpFall");
		++g_attempts;
		g_retryTime = kRetryDelay;
		if (g_loggedFixes < 50) {
			++g_loggedFixes;
			SKSE::log::info("ground animation in the air -> JumpFall #{} (accepted={}, air {:.2f} s, vz {:.0f})",
				g_attempts, accepted, g_airTime, g_vz.load());
		}
	}

	struct PlayerUpdate
	{
		static void thunk(RE::PlayerCharacter* a_player, float a_delta)
		{
			auto* controller = a_player ? a_player->GetCharController() : nullptr;
			if (controller) {
				const bool supported = PhysicalSupported(controller);
				g_supported = supported;
				SetClipGuard(a_player, g_glide.load() && !supported);
				if (g_glide.load() && !supported) {
					if (!g_loggedFirstGlide.exchange(true)) {
						SKSE::log::info("glide active (maxFall={:.1f} units/s)", g_maxFall.load());
					}
					ApplyGlide(controller);
					KeepFallPose(a_player, a_delta);
				} else {
					ResetFallPose();
				}
			}
			original(a_player, a_delta);
			// v1.2.1: the engine can destroy and replace the character controller inside the player update
			// (race switch: SetRace, vampire/werewolf form...). Never reuse the pointer taken before it.
			controller = a_player ? a_player->GetCharController() : nullptr;
			if (!controller) {
				g_vz = 0.0f;
			} else {
				if (g_glide.load() && !PhysicalSupported(controller)) {
					ApplyGlide(controller);
				}
				RE::hkVector4 velocity;
				controller->GetLinearVelocityImpl(velocity);
				g_vz = velocity.quad.m128_f32[2] * RE::bhkWorld::GetWorldScaleInverse();
			}
		}
		static inline REL::Relocation<decltype(thunk)> original;
	};

	namespace Papyrus
	{
		constexpr auto kScript = "PSQDJ_Native";

		void SetGlide(RE::StaticFunctionTag*, bool a_on, float a_maxFall)
		{
			g_maxFall = a_maxFall > 1.0f ? a_maxFall : 50.0f;
			g_glide = a_on;
		}
		bool IsSupported(RE::StaticFunctionTag*) { return g_supported.load(); }
		float GetVerticalSpeed(RE::StaticFunctionTag*) { return g_vz.load(); }
		std::int32_t GetVersion(RE::StaticFunctionTag*) { return kVersion; }

		bool Register(RE::BSScript::IVirtualMachine* a_vm)
		{
			a_vm->RegisterFunction("SetGlide", kScript, SetGlide);
			a_vm->RegisterFunction("IsSupported", kScript, IsSupported);
			a_vm->RegisterFunction("GetVerticalSpeed", kScript, GetVerticalSpeed);
			a_vm->RegisterFunction("GetVersion", kScript, GetVersion);
			return true;
		}
	}

	void OnMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		switch (a_msg->type) {
		case SKSE::MessagingInterface::kNewGame:
		case SKSE::MessagingInterface::kPreLoadGame:
			g_glide = false;
			break;
		default:
			break;
		}
	}
}

extern "C" __declspec(dllexport) constinit SKSE::PluginVersionData SKSEPlugin_Version = [] {
	SKSE::PluginVersionData v;
	v.PluginVersion({ 1, 2, 1, 0 });
	v.PluginName("PSQGlide");
	v.AuthorName("Stani83");
	v.UsesAddressLibrary();
	v.UsesNoStructs();
	return v;
}();

extern "C" __declspec(dllexport) bool SKSEPlugin_Query(const SKSE::QueryInterface* a_skse, SKSE::PluginInfo* a_info)
{
	if (!a_skse || !a_info) {
		return false;
	}
	a_info->infoVersion = SKSE::PluginInfo::kVersion;
	a_info->name = "PSQGlide";
	a_info->version = REL::Version(1, 2, 1, 0).pack();
	return !a_skse->IsEditor();
}

extern "C" __declspec(dllexport) bool SKSEPlugin_Load(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse);
	SKSE::log::info("PSQGlide 1.2.1 loaded (API {})", kVersion);

	REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_PlayerCharacter[0] };
	PlayerUpdate::original = vtbl.write_vfunc(0xAD, PlayerUpdate::thunk);
	REL::Relocation<std::uintptr_t> clipVtbl{ RE::VTABLE_hkbClipGenerator[0] };
	ClipUpdate::original = clipVtbl.write_vfunc(5, ClipUpdate::thunk);

	if (!SKSE::GetPapyrusInterface()->Register(Papyrus::Register)) {
		SKSE::log::error("Papyrus registration failed");
	}
	SKSE::GetMessagingInterface()->RegisterListener(OnMessage);
	return true;
}
