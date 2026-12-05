// PSQGlide — SKSE plugin for "PSQ Succubus Double Jump" (succubus glide on held Jump).
// Copyright (C) 2026 Stani83. GPL-3.0-or-later (see LICENSE).
//
// While the Papyrus script has glide switched on (PSQDJ_Native.SetGlide(true, maxFall)) and the player is
// not standing on ground, every frame before the player update:
//   * the character controller's fall timer is cleared and the fall start height moved to the current height
//     (the engine otherwise "lands" a slowly falling actor mid-air every ~6 s -> running animation in the air;
//     same technique as Wingflight's clearFall, github.com/RoVerehr/Wingflight, GPL-3.0-or-later);
//   * the downward speed is capped at maxFall (Skyrim units/s) -> a real parachute-like descent, native gravity.
// Papyrus API (script PSQDJ_Native, all global native):
//   Function SetGlide(Bool abOn, Float afMaxFallSpeed)
//   Bool Function IsSupported()          ; player controller stands on ground (surface normal z > 0.45)
//   Float Function GetVerticalSpeed()    ; Skyrim units/s, negative = falling
//   Int Function GetVersion()

#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

#include <atomic>

namespace
{
	constexpr int kVersion = 1;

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

	struct PlayerUpdate
	{
		static void thunk(RE::PlayerCharacter* a_player, float a_delta)
		{
			auto* controller = a_player ? a_player->GetCharController() : nullptr;
			if (controller) {
				const bool supported = PhysicalSupported(controller);
				g_supported = supported;
				if (g_glide.load() && !supported) {
					if (!g_loggedFirstGlide.exchange(true)) {
						SKSE::log::info("glide active (maxFall={:.1f} units/s)", g_maxFall.load());
					}
					ApplyGlide(controller);
				}
			}
			original(a_player, a_delta);
			if (controller) {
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
	v.PluginVersion({ 1, 0, 0, 0 });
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
	a_info->version = REL::Version(1, 0, 0, 0).pack();
	return !a_skse->IsEditor();
}

extern "C" __declspec(dllexport) bool SKSEPlugin_Load(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse);
	SKSE::log::info("PSQGlide {} loaded", kVersion);

	REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_PlayerCharacter[0] };
	PlayerUpdate::original = vtbl.write_vfunc(0xAD, PlayerUpdate::thunk);

	if (!SKSE::GetPapyrusInterface()->Register(Papyrus::Register)) {
		SKSE::log::error("Papyrus registration failed");
	}
	SKSE::GetMessagingInterface()->RegisterListener(OnMessage);
	return true;
}
