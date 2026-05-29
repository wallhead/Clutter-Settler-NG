#include "pch.h"

namespace
{
	enum class CleanApproach : std::uint8_t
	{
		kDirectRefresh
	};

	constexpr std::uint32_t kDefaultHotkey = 79;       // numpad 1.
	constexpr std::uint32_t kDefaultLeftShift = 42;    // left Shift.
	constexpr std::uint32_t kDefaultRightShift = 54;   // right Shift.
	constexpr std::uint32_t kDefaultCleanRadius = 10000;
	constexpr std::uint32_t kDefaultMoveTolerance = 8;
	constexpr std::uint32_t kDefaultAutoMoveTolerance = 25;
	constexpr std::uint32_t kDefaultAutoCleanDelayMs = 1000;
	constexpr std::uint32_t kDefaultAutoCleanRetryMs = 500;
	constexpr std::uint32_t kDefaultAutoCleanMaxRetries = 6;
	constexpr std::uint32_t kDefaultAutoCleanCooldownMs = 1500;

	std::uint32_t g_hotkey = kDefaultHotkey;
	std::uint32_t g_leftShift = kDefaultLeftShift;
	std::uint32_t g_rightShift = kDefaultRightShift;
	float g_cleanRadius = static_cast<float>(kDefaultCleanRadius);
	float g_moveToleranceSquared = static_cast<float>(kDefaultMoveTolerance * kDefaultMoveTolerance);
	float g_autoMoveToleranceSquared = static_cast<float>(kDefaultAutoMoveTolerance * kDefaultAutoMoveTolerance);
	bool g_leftShiftPressed = false;
	bool g_rightShiftPressed = false;
	bool g_hotkeyPressed = false;
	bool g_autoCleanEnabled = true;
	bool g_verboseMovedRefs = false;
	std::uint32_t g_autoCleanDelayMs = kDefaultAutoCleanDelayMs;
	std::uint32_t g_autoCleanRetryMs = kDefaultAutoCleanRetryMs;
	std::uint32_t g_autoCleanMaxRetries = kDefaultAutoCleanMaxRetries;
	std::uint32_t g_autoCleanCooldownMs = kDefaultAutoCleanCooldownMs;
	RE::FormID g_lastAutoCleanCell = 0;
	std::chrono::steady_clock::time_point g_lastAutoCleanTime{};
	std::mutex g_cleanMutex;

	struct PendingAutoClean
	{
		bool active = false;
		RE::FormID cellID = 0;
		std::uint32_t attempt = 0;
		std::chrono::steady_clock::time_point due{};
	};

	PendingAutoClean g_pendingAutoClean;
	std::mutex g_autoCleanMutex;
	std::condition_variable g_autoCleanCv;
	std::jthread g_autoCleanWorker;

	bool IsLooseClutterType(RE::FormType a_type)
	{
		switch (a_type) {
		case RE::FormType::Ammo:
		case RE::FormType::Armor:
		case RE::FormType::Book:
		case RE::FormType::Ingredient:
		case RE::FormType::KeyMaster:
		case RE::FormType::Misc:
		case RE::FormType::MovableStatic:
		case RE::FormType::AlchemyItem:
		case RE::FormType::Scroll:
		case RE::FormType::SoulGem:
		case RE::FormType::Weapon:
			return true;
		default:
			return false;
		}
	}

	constexpr std::string_view ApproachName(CleanApproach a_approach)
	{
		switch (a_approach) {
		case CleanApproach::kDirectRefresh:
			return "DirectRefresh";
		default:
			return "Unknown";
		}
	}

	bool IsGeneratedReference(RE::TESObjectREFR* a_ref)
	{
		const auto dataHandler = RE::TESDataHandler::GetSingleton();
		return !dataHandler || dataHandler->IsGeneratedID(a_ref->GetFormID());
	}

	bool HasAnyReferenceAlias(RE::TESObjectREFR* a_ref)
	{
		return a_ref->extraList.HasQuestObjectAlias() ||
		       a_ref->extraList.GetByType<RE::ExtraAliasInstanceArray>() ||
		       a_ref->extraList.GetByType<RE::ExtraFromAlias>();
	}

	bool HasMotionType(RE::TESObjectREFR* a_ref, RE::hkpMotion::MotionType a_motionType)
	{
		const auto root = a_ref ? a_ref->Get3D() : nullptr;
		if (!root) {
			return false;
		}

		bool found = false;
		RE::BSVisit::TraverseScenegraphCollision(root, [&](RE::bhkNiCollisionObject* a_collision) {
			const auto bhkBody = a_collision && a_collision->body ? a_collision->body->AsBhkRigidBody() : nullptr;
			const auto rigidBody = bhkBody ? bhkBody->GetRigidBody() : nullptr;
			if (rigidBody && rigidBody->motion.type == a_motionType) {
				found = true;
				return RE::BSVisit::BSVisitControl::kStop;
			}

			return RE::BSVisit::BSVisitControl::kContinue;
		});

		return found;
	}

	bool HasSweepProtectedState(RE::TESObjectREFR* a_ref)
	{
		if (IsGeneratedReference(a_ref) || HasAnyReferenceAlias(a_ref) || a_ref->HasQuestObject()) {
			return true;
		}

		return HasMotionType(a_ref, RE::hkpMotion::MotionType::kKeyframed);
	}

	bool IsSameEditorSpace(RE::TESObjectREFR* a_ref, RE::TESForm* a_worldOrCell)
	{
		return !a_worldOrCell || a_worldOrCell == a_ref->GetParentCell() || a_worldOrCell == a_ref->GetWorldspace();
	}

	struct EditorTransform
	{
		RE::NiPoint3 position;
		RE::NiPoint3 rotation;
	};

	EditorTransform GetEditorTransform(RE::TESObjectREFR* a_ref)
	{
		auto position = a_ref->GetStartingLocation();
		auto rotation = a_ref->GetStartingAngle();

		RE::TESForm* worldOrCell = nullptr;
		if (a_ref->GetEditorLocation(position, rotation, worldOrCell, a_ref->GetParentCell()) && IsSameEditorSpace(a_ref, worldOrCell)) {
			return { position, rotation };
		}

		return { a_ref->GetStartingLocation(), a_ref->GetStartingAngle() };
	}

	bool IsDisplaced(RE::TESObjectREFR* a_ref, const EditorTransform& a_transform, float a_moveToleranceSquared)
	{
		const auto current = a_ref->GetPosition();
		const auto dx = current.x - a_transform.position.x;
		const auto dy = current.y - a_transform.position.y;
		const auto dz = current.z - a_transform.position.z;
		return (dx * dx + dy * dy + dz * dz) > a_moveToleranceSquared;
	}

	struct ResetStats
	{
		std::uint32_t scanned = 0;
		std::uint32_t looseType = 0;
		std::uint32_t editorLocation = 0;
		std::uint32_t loaded3D = 0;
		std::uint32_t protectedRef = 0;
		std::uint32_t alreadyPlaced = 0;
		std::uint32_t displaced = 0;
		std::uint32_t moved = 0;
		std::uint32_t failed = 0;
	};

	bool MoveReference(RE::TESObjectREFR* a_ref, const EditorTransform& a_transform, CleanApproach a_approach)
	{
		switch (a_approach) {
		case CleanApproach::kDirectRefresh:
			a_ref->SetPosition(a_transform.position);
			a_ref->SetAngle(a_transform.rotation);
			if (a_ref->Is3DLoaded()) {
				a_ref->Update3DPosition(true);
				a_ref->MoveHavok(false);
			}
			return true;
		default:
			return false;
		}
	}

	ResetStats SweepStyleReset(
		RE::TESObjectREFR* a_player,
		CleanApproach a_approach,
		bool a_onlyDisplaced,
		float a_moveToleranceSquared,
		std::string_view a_reason)
	{
		ResetStats stats;
		if (!a_player || !a_player->GetParentCell() || !a_player->GetParentCell()->IsInteriorCell()) {
			logger::info("{} {} skipped: player is not in an interior cell", a_reason, ApproachName(a_approach));
			return stats;
		}

		std::scoped_lock lock(g_cleanMutex);

		std::vector<RE::NiPointer<RE::TESObjectREFR>> refsToMove;
		std::vector<EditorTransform> transformsToMove;
		std::vector<RE::NiPointer<RE::TESObjectREFR>> candidates;

		if (const auto tes = RE::TES::GetSingleton()) {
			tes->ForEachReferenceInRange(a_player, g_cleanRadius, [&](RE::TESObjectREFR* a_ref) {
				++stats.scanned;
				if (a_ref && a_ref != a_player) {
					candidates.emplace_back(a_ref);
				}

				return RE::BSContainer::ForEachResult::kContinue;
			});
		}

		for (const auto& candidate : candidates) {
			const auto a_ref = candidate.get();
			if (!a_ref || a_ref->IsDisabled() || a_ref->IsMarkedForDeletion()) {
				continue;
			}

			const auto baseObject = a_ref->GetObjectReference();
			if (!baseObject || !IsLooseClutterType(baseObject->GetFormType())) {
				continue;
			}
			++stats.looseType;

			if (!a_ref->Is3DLoaded()) {
				continue;
			}
			++stats.loaded3D;

			if (HasSweepProtectedState(a_ref)) {
				++stats.protectedRef;
				continue;
			}

			const auto transform = GetEditorTransform(a_ref);
			++stats.editorLocation;

			if (a_onlyDisplaced && !IsDisplaced(a_ref, transform, a_moveToleranceSquared)) {
				++stats.alreadyPlaced;
				continue;
			}
			++stats.displaced;

			refsToMove.emplace_back(a_ref);
			transformsToMove.emplace_back(transform);
		}

		for (std::size_t i = 0; i < refsToMove.size(); ++i) {
			const auto& ref = refsToMove[i];
			if (!ref) {
				continue;
			}

			const auto previous = ref->GetPosition();
			if (MoveReference(ref.get(), transformsToMove[i], a_approach)) {
				++stats.moved;
				if (g_verboseMovedRefs) {
					const auto baseObject = ref->GetObjectReference();
					const auto& target = transformsToMove[i].position;
					logger::info(
						"{} moved ref={:08X} base={:08X} type={} pos=({:.2f},{:.2f},{:.2f}) -> editor=({:.2f},{:.2f},{:.2f})",
						a_reason,
						ref->GetFormID(),
						baseObject ? baseObject->GetFormID() : 0,
						baseObject ? static_cast<std::uint32_t>(baseObject->GetFormType()) : 0,
						previous.x,
						previous.y,
						previous.z,
						target.x,
						target.y,
						target.z);
				}
			} else {
				++stats.failed;
			}
		}

		logger::info(
			"{} {} sweep-style range: radius={}, toleranceSquared={}, scanned={}, loose={}, editor={}, loaded3D={}, protected={}, alreadyPlaced={}, displaced={}, moved={}, failed={}",
			a_reason,
			ApproachName(a_approach),
			g_cleanRadius,
			a_moveToleranceSquared,
			stats.scanned,
			stats.looseType,
			stats.editorLocation,
			stats.loaded3D,
			stats.protectedRef,
			stats.alreadyPlaced,
			stats.displaced,
			stats.moved,
			stats.failed);

		return stats;
	}

	void CleanCurrentCell(CleanApproach a_approach)
	{
		const auto player = RE::PlayerCharacter::GetSingleton();
		SweepStyleReset(player, a_approach, true, g_moveToleranceSquared, "Hotkey");
	}

	bool IsGameplayInputAllowed();
	void CleanLoadedPlayerInterior(RE::FormID a_cellID, std::uint32_t a_attempt);

	void ScheduleAutoClean(RE::FormID a_cellID, std::uint32_t a_delayMs, std::uint32_t a_attempt)
	{
		if (!g_autoCleanEnabled) {
			return;
		}

		{
			std::scoped_lock lock(g_autoCleanMutex);
			g_pendingAutoClean.active = true;
			g_pendingAutoClean.cellID = a_cellID;
			g_pendingAutoClean.attempt = a_attempt;
			g_pendingAutoClean.due = std::chrono::steady_clock::now() + std::chrono::milliseconds(a_delayMs);
		}

		g_autoCleanCv.notify_one();
	}

	void AutoCleanWorker(std::stop_token a_stopToken)
	{
		std::unique_lock lock(g_autoCleanMutex);
		while (!a_stopToken.stop_requested()) {
			if (!g_pendingAutoClean.active) {
				g_autoCleanCv.wait_for(lock, std::chrono::milliseconds(250));
				continue;
			}

			const auto now = std::chrono::steady_clock::now();
			if (now < g_pendingAutoClean.due) {
				const auto remaining = g_pendingAutoClean.due - now;
				const auto waitTime = remaining < std::chrono::milliseconds(250) ? remaining : std::chrono::milliseconds(250);
				g_autoCleanCv.wait_for(lock, waitTime);
				continue;
			}

			const auto cellID = g_pendingAutoClean.cellID;
			const auto attempt = g_pendingAutoClean.attempt;
			g_pendingAutoClean.active = false;

			lock.unlock();
			if (const auto task = SKSE::GetTaskInterface()) {
				task->AddTask([cellID, attempt]() {
					CleanLoadedPlayerInterior(cellID, attempt);
				});
			}
			lock.lock();
		}
	}

	void StartAutoCleanWorker()
	{
		if (g_autoCleanWorker.joinable()) {
			return;
		}

		g_autoCleanWorker = std::jthread(AutoCleanWorker);
	}

	void CleanLoadedPlayerInterior(RE::FormID a_cellID, std::uint32_t a_attempt)
	{
		if (!g_autoCleanEnabled) {
			return;
		}

		const auto player = RE::PlayerCharacter::GetSingleton();
		const auto playerCell = player ? player->GetParentCell() : nullptr;
		if (!player || !playerCell || playerCell->GetFormID() != a_cellID || !playerCell->IsInteriorCell()) {
			return;
		}

		const auto loadedCell = RE::TESForm::LookupByID<RE::TESObjectCELL>(a_cellID);
		if (!loadedCell || loadedCell != playerCell) {
			return;
		}

		if (!IsGameplayInputAllowed()) {
			if (a_attempt < g_autoCleanMaxRetries) {
				logger::debug("AutoLoad retry scheduled for cell {:08X}: gameplay input is not allowed yet", a_cellID);
				ScheduleAutoClean(a_cellID, g_autoCleanRetryMs, a_attempt + 1);
			} else {
				logger::debug("AutoLoad gave up for cell {:08X}: gameplay input stayed unavailable", a_cellID);
			}
			return;
		}

		const auto now = std::chrono::steady_clock::now();
		if (g_lastAutoCleanCell == a_cellID &&
		    now - g_lastAutoCleanTime < std::chrono::milliseconds(g_autoCleanCooldownMs)) {
			logger::debug("AutoLoad skipped duplicate cell {:08X}", a_cellID);
			return;
		}

		g_lastAutoCleanCell = a_cellID;
		g_lastAutoCleanTime = now;

		SweepStyleReset(player, CleanApproach::kDirectRefresh, true, g_autoMoveToleranceSquared, "AutoLoad");
	}

	std::uint32_t LoadIniValue(
		const wchar_t* a_section,
		const wchar_t* a_key,
		std::uint32_t a_default,
		std::uint32_t a_min,
		std::uint32_t a_max)
	{
		wchar_t buffer[32]{};
		const auto length = GetPrivateProfileStringW(
			a_section,
			a_key,
			L"",
			buffer,
			static_cast<DWORD>(std::size(buffer)),
			L".\\Data\\SKSE\\Plugins\\ClutterSettlerNG.ini");

		if (length == 0 || buffer[0] == L'-') {
			return a_default;
		}

		wchar_t* end = nullptr;
		errno = 0;
		const auto parsed = std::wcstoul(buffer, std::addressof(end), 10);
		if (end == buffer || errno == ERANGE) {
			return a_default;
		}

		while (*end == L' ' || *end == L'\t') {
			++end;
		}
		if (*end != L'\0') {
			return a_default;
		}

		return std::clamp(static_cast<std::uint32_t>(parsed), a_min, a_max);
	}

	bool LoadIniBool(const wchar_t* a_section, const wchar_t* a_key, bool a_default)
	{
		const auto value = GetPrivateProfileIntW(
			a_section,
			a_key,
			a_default ? 1 : 0,
			L".\\Data\\SKSE\\Plugins\\ClutterSettlerNG.ini");

		return value != 0;
	}

	bool IsSystemShiftPressed()
	{
		const auto inputManager = RE::BSInputDeviceManager::GetSingleton();
		const auto keyboard = inputManager ? reinterpret_cast<RE::BSKeyboardDevice*>(inputManager->GetKeyboard()) : nullptr;
		return keyboard && (keyboard->IsPressed(g_leftShift) || keyboard->IsPressed(g_rightShift));
	}

	bool IsGameplayInputAllowed()
	{
		const auto ui = RE::UI::GetSingleton();
		return !ui || (!ui->GameIsPaused() && !ui->IsApplicationMenuOpen());
	}

	bool IsShiftPressed()
	{
		if (!IsSystemShiftPressed()) {
			g_leftShiftPressed = false;
			g_rightShiftPressed = false;
		}

		return g_leftShiftPressed || g_rightShiftPressed || IsSystemShiftPressed();
	}

	bool TryGetApproachForKey(std::uint32_t a_key, CleanApproach& a_approach)
	{
		if (a_key == g_hotkey) {
			a_approach = CleanApproach::kDirectRefresh;
			return true;
		}

		return false;
	}

	class InputSink final : public RE::BSTEventSink<RE::InputEvent*>
	{
	public:
		static InputSink* GetSingleton()
		{
			static InputSink singleton;
			return std::addressof(singleton);
		}

		RE::BSEventNotifyControl ProcessEvent(
			RE::InputEvent* const* a_eventList,
			RE::BSTEventSource<RE::InputEvent*>*) override
		{
			if (!a_eventList) {
				return RE::BSEventNotifyControl::kContinue;
			}

			IsShiftPressed();

			for (auto event = *a_eventList; event; event = event->next) {
				if (event->eventType != RE::INPUT_EVENT_TYPE::kButton) {
					continue;
				}

				const auto button = event->AsButtonEvent();
				if (!button || button->GetDevice() != RE::INPUT_DEVICE::kKeyboard || !button->IsDown()) {
					if (button && button->GetDevice() == RE::INPUT_DEVICE::kKeyboard && button->IsUp()) {
						const auto key = button->GetIDCode();
						if (key == g_leftShift) {
							g_leftShiftPressed = false;
						} else if (key == g_rightShift) {
							g_rightShiftPressed = false;
						} else if (key == g_hotkey) {
							g_hotkeyPressed = false;
						}
					}
					continue;
				}

				const auto key = button->GetIDCode();
				if (key == g_leftShift) {
					g_leftShiftPressed = true;
					continue;
				}
				if (key == g_rightShift) {
					g_rightShiftPressed = true;
					continue;
				}

				CleanApproach approach;
				if (TryGetApproachForKey(key, approach) && IsShiftPressed() && IsGameplayInputAllowed()) {
					if (g_hotkeyPressed) {
						continue;
					}
					g_hotkeyPressed = true;
					if (const auto task = SKSE::GetTaskInterface()) {
						task->AddTask([approach]() {
							CleanCurrentCell(approach);
						});
					}
				}
			}

			return RE::BSEventNotifyControl::kContinue;
		}
	};

	class CellFullyLoadedSink final : public RE::BSTEventSink<RE::TESCellFullyLoadedEvent>
	{
	public:
		static CellFullyLoadedSink* GetSingleton()
		{
			static CellFullyLoadedSink singleton;
			return std::addressof(singleton);
		}

		RE::BSEventNotifyControl ProcessEvent(
			const RE::TESCellFullyLoadedEvent* a_event,
			RE::BSTEventSource<RE::TESCellFullyLoadedEvent>*) override
		{
			if (a_event && a_event->cell) {
				if (g_autoCleanEnabled) {
					const auto cellID = a_event->cell->GetFormID();
					ScheduleAutoClean(cellID, g_autoCleanDelayMs, 0);
				}
			}

			return RE::BSEventNotifyControl::kContinue;
		}
	};

	void MessageHandler(SKSE::MessagingInterface::Message* a_message)
	{
		if (a_message->type != SKSE::MessagingInterface::kDataLoaded) {
			return;
		}

		g_hotkey = LoadIniValue(L"Hotkey", L"KeyDXScanCode", kDefaultHotkey, 1, 255);
		g_leftShift = LoadIniValue(L"Hotkey", L"LeftShiftDXScanCode", kDefaultLeftShift, 1, 255);
		g_rightShift = LoadIniValue(L"Hotkey", L"RightShiftDXScanCode", kDefaultRightShift, 1, 255);
		g_cleanRadius = static_cast<float>(LoadIniValue(L"Clean", L"Radius", kDefaultCleanRadius, 100, 50000));
		const auto moveTolerance = LoadIniValue(L"Clean", L"MoveTolerance", kDefaultMoveTolerance, 0, 10000);
		g_moveToleranceSquared = static_cast<float>(moveTolerance) * static_cast<float>(moveTolerance);
		g_autoCleanEnabled = LoadIniBool(L"AutoClean", L"Enabled", true);
		g_autoCleanDelayMs = LoadIniValue(L"AutoClean", L"DelayMs", kDefaultAutoCleanDelayMs, 0, 10000);
		g_autoCleanRetryMs = LoadIniValue(L"AutoClean", L"RetryMs", kDefaultAutoCleanRetryMs, 100, 5000);
		g_autoCleanMaxRetries = LoadIniValue(L"AutoClean", L"MaxRetries", kDefaultAutoCleanMaxRetries, 0, 50);
		g_autoCleanCooldownMs = LoadIniValue(L"AutoClean", L"CooldownMs", kDefaultAutoCleanCooldownMs, 0, 60000);
		const auto autoMoveTolerance = LoadIniValue(L"AutoClean", L"MoveTolerance", kDefaultAutoMoveTolerance, 0, 10000);
		g_autoMoveToleranceSquared = static_cast<float>(autoMoveTolerance) * static_cast<float>(autoMoveTolerance);
		g_verboseMovedRefs = LoadIniBool(L"Debug", L"VerboseMovedRefs", false);
		StartAutoCleanWorker();

		if (const auto inputManager = RE::BSInputDeviceManager::GetSingleton()) {
			inputManager->AddEventSink(InputSink::GetSingleton());
			logger::info(
				"Registered input sink. Hotkey: Shift ({}/{}) + DirectRefresh={}, radius={}, moveTolerance={}",
				g_leftShift,
				g_rightShift,
				g_hotkey,
				g_cleanRadius,
				moveTolerance);
		} else {
			logger::error("Could not register input sink: BSInputDeviceManager is unavailable");
		}

		if (const auto eventSource = RE::ScriptEventSourceHolder::GetSingleton()) {
			eventSource->AddEventSink<RE::TESCellFullyLoadedEvent>(CellFullyLoadedSink::GetSingleton());
			logger::info(
				"Registered interior load clean sink using DirectRefresh, enabled={}, delayMs={}, retryMs={}, maxRetries={}, cooldownMs={}, autoMoveTolerance={}, verboseMovedRefs={}",
				g_autoCleanEnabled,
				g_autoCleanDelayMs,
				g_autoCleanRetryMs,
				g_autoCleanMaxRetries,
				g_autoCleanCooldownMs,
				autoMoveTolerance,
				g_verboseMovedRefs);
		} else {
			logger::error("Could not register cell loaded sink: ScriptEventSourceHolder is unavailable");
		}
	}
}

extern "C" DLLEXPORT bool SKSEAPI SKSEPlugin_Load(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse);

	auto messaging = SKSE::GetMessagingInterface();
	if (!messaging || !messaging->RegisterListener("SKSE", MessageHandler)) {
		return false;
	}

	return true;
}
