#include <SimpleIni.h>

static std::vector<RE::TESObjectARMO*> g_armors;
static float g_chanceToActivate = 20.0f;
static bool g_onlyFemale = true;
static bool g_unequipSlotOnAhegaoStart = true;
static RE::ActorHandle g_currentSpeaker;

struct TongueState {
	RE::TESObjectARMO* currentArmor = nullptr;
	RE::TESObjectARMO* lastArmorUnequipped = nullptr;
	bool tongueOn = false;
	bool talking = false;
	bool firstPoll = true;
	bool mfgActive = false;
	std::shared_ptr<std::atomic<bool>> stop;
};

static std::unordered_map<RE::FormID, TongueState> g_states;

static std::mt19937& Rng()
{
	thread_local std::mt19937 gen{ std::random_device{}() };
	return gen;
}

static size_t RandIndex(size_t n)
{
	return std::uniform_int_distribution<size_t>(0, n - 1)(Rng());
}

static bool IsTongue(const RE::TESBoundObject* obj)
{
	return std::find(g_armors.begin(), g_armors.end(), obj) != g_armors.end();
}

static RE::BGSBipedObjectForm::BipedObjectSlot LowestSlot(const RE::TESObjectARMO* armor)
{
	const auto raw = armor->GetSlotMask().underlying();
	return static_cast<RE::BGSBipedObjectForm::BipedObjectSlot>(
		raw & static_cast<std::uint32_t>(-static_cast<std::int32_t>(raw)));
}

static void ExecuteConsoleCommand(const std::string& command, RE::TESObjectREFR* targetRef)
{
	const auto scriptFactory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::Script>();
	const auto script = scriptFactory ? scriptFactory->Create() : nullptr;
	if (script) {
		script->SetCommand(command);
		script->CompileAndRun(targetRef);
		delete script;
	}
}

static void RemoveTongueCopies(RE::Actor* npc, const RE::TESObjectARMO* only)
{
	if (!npc) return;

	auto* equipManager = RE::ActorEquipManager::GetSingleton();

	auto inventory = npc->GetInventory([only](RE::TESBoundObject& obj) {
		return only ? (&obj == only) : IsTongue(&obj);
		});

	for (auto& [obj, entry] : inventory) {
		if (!obj || entry.first <= 0) continue;

		if (entry.second && entry.second->IsWorn() && equipManager) {
			equipManager->UnequipObject(npc, obj, nullptr, 1, nullptr, false, true, false, true, nullptr);
		}
		npc->RemoveItem(obj, entry.first, RE::ITEM_REMOVE_REASON::kRemove, nullptr, nullptr);
	}
}

static void CleanupLoadedActors()
{
	if (g_armors.empty()) return;

	auto* lists = RE::ProcessLists::GetSingleton();
	if (!lists) return;

	for (auto& handle : lists->highActorHandles) {
		if (auto actor = handle.get()) {
			RemoveTongueCopies(actor.get(), nullptr);
		}
	}
}

struct MfgPreset {
	int expression;
	int phonemes[2];
	int modifiers[3][2];
};

static constexpr MfgPreset kPresets[] = {
	{ 1,{ 12, 11 },{ { 11, 90 },{ 0, 40 },{ 1, 50 } } },
	{ 1,{ 1, 3 },{ { 6, 100 },{ 7, 100 },{ 11, 100 } } },
	{ 6,{ 0, 6 },{ { 6, 100 },{ 7, 100 },{ 11, 100 } } },
	{ 8,{ 11, 10 },{ { 6, 100 },{ 7, 100 },{ 11, 100 } } },
	{ 9,{ 12, 13 },{ { 6, 100 },{ 7, 100 },{ 11, 100 } } },
	{ 16,{ 5, 14 },{ { 6, 100 },{ 7, 100 },{ 11, 100 } } },
};

static void StartAhegaoMfg(RE::Actor* npc)
{
	const auto& p = kPresets[RandIndex(std::size(kPresets))];

	ExecuteConsoleCommand(std::format("mfg expression {} 100", p.expression), npc);
	for (int ph : p.phonemes) {
		ExecuteConsoleCommand(std::format("mfg phoneme {} 100", ph), npc);
	}
	for (const auto& m : p.modifiers) {
		ExecuteConsoleCommand(std::format("mfg modifier {} {}", m[0], m[1]), npc);
	}
}

static void EndAhegaoMfg(RE::Actor* npc)
{
	for (int e : { 1, 6, 8, 9, 16 }) {
		ExecuteConsoleCommand(std::format("mfg expression {} 0", e), npc);
	}
	for (int ph : { 0, 1, 3, 5, 6, 10, 11, 12, 13, 14 }) {
		ExecuteConsoleCommand(std::format("mfg phoneme {} 0", ph), npc);
	}
	for (int m : { 0, 1, 6, 7, 11 }) {
		ExecuteConsoleCommand(std::format("mfg modifier {} 0", m), npc);
	}
}

static void StartAhegao(RE::Actor* npc, TongueState& state)
{
	if (!npc || !state.currentArmor || state.tongueOn) return;

	auto* equipManager = RE::ActorEquipManager::GetSingleton();
	if (!equipManager) return;

	if (!state.currentArmor->GetSlotMask()) return;

	auto* equipSlot = state.currentArmor->GetEquipSlot();
	auto* currentlyWorn = npc->GetWornArmor(LowestSlot(state.currentArmor));

	if (currentlyWorn) {
		if (!g_unequipSlotOnAhegaoStart) return;

		state.lastArmorUnequipped = currentlyWorn;
		equipManager->UnequipObject(npc, currentlyWorn, nullptr, 1, currentlyWorn->GetEquipSlot(), false, true, false, true, nullptr);
	}

	npc->AddObjectToContainer(state.currentArmor, nullptr, 1, nullptr);
	equipManager->EquipObject(npc, state.currentArmor, nullptr, 1, equipSlot, false, true, false, true);
	state.tongueOn = true;

	StartAhegaoMfg(npc);
	state.mfgActive = true;
}

static void EndAhegao(RE::Actor* npc, TongueState& state)
{
	if (!npc) return;

	if (state.tongueOn && state.currentArmor) {
		auto* equipManager = RE::ActorEquipManager::GetSingleton();

		RemoveTongueCopies(npc, state.currentArmor);
		state.tongueOn = false;

		if (state.lastArmorUnequipped && equipManager && !IsTongue(state.lastArmorUnequipped)) {
			equipManager->EquipObject(npc, state.lastArmorUnequipped, nullptr, 1,
				state.lastArmorUnequipped->GetEquipSlot(), false, true, false, true);
		}
		state.lastArmorUnequipped = nullptr;
	}

	if (state.mfgActive) {
		EndAhegaoMfg(npc);
		state.mfgActive = false;
	}
}

static void Tick(RE::ActorHandle handle, RE::FormID id, const std::shared_ptr<std::atomic<bool>>& stop)
{
	if (stop->load()) return;

	auto it = g_states.find(id);
	if (it == g_states.end() || it->second.stop != stop) {
		stop->store(true);
		return;
	}

	auto npc = handle.get();
	if (!npc) {
		stop->store(true);
		g_states.erase(it);
		return;
	}

	auto& state = it->second;

	const bool talking = npc->GetActorRuntimeData().voiceTimer > 0.0f;

	if (state.firstPoll || talking != state.talking) {
		if (talking) {
			EndAhegao(npc.get(), state);
		}
		else {
			const float roll = std::uniform_real_distribution<float>(0.0f, 100.0f)(Rng());
			if (roll < g_chanceToActivate) {
				StartAhegao(npc.get(), state);
			}
		}
		state.talking = talking;
		state.firstPoll = false;
	}
}

static void BeginDialogue(RE::Actor* npc)
{
	if (!npc || g_armors.empty()) return;

	const RE::FormID id = npc->GetFormID();

	if (auto old = g_states.find(id); old != g_states.end()) {
		old->second.stop->store(true);
		EndAhegao(npc, old->second);
		g_states.erase(old);
	}

	auto stop = std::make_shared<std::atomic<bool>>(false);
	auto& state = g_states[id];
	state.stop = stop;
	state.currentArmor = g_armors[RandIndex(g_armors.size())];

	const RE::ActorHandle handle = npc->GetHandle();

	std::thread([handle, id, stop]() {
		std::this_thread::sleep_for(std::chrono::seconds(1));

		constexpr int kMaxAttempts = 600;
		for (int i = 0; i < kMaxAttempts && !stop->load(); ++i) {
			auto* taskInterface = SKSE::GetTaskInterface();
			if (!taskInterface) break;

			taskInterface->AddTask([handle, id, stop]() { Tick(handle, id, stop); });
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
		}
		}).detach();
}

static void EndDialogue(RE::Actor* npc)
{
	if (!npc) return;

	auto it = g_states.find(npc->GetFormID());
	if (it == g_states.end()) return;

	it->second.stop->store(true);
	EndAhegao(npc, it->second);
	g_states.erase(it);
}

static void StopAll()
{
	for (auto& [id, state] : g_states) {
		if (state.stop) state.stop->store(true);
	}
	g_states.clear();
	g_currentSpeaker.reset();
}

class DialogueEventSink :
	public RE::BSTEventSink<RE::MenuOpenCloseEvent>
{
public:
	static DialogueEventSink* GetSingleton()
	{
		static DialogueEventSink instance;
		return &instance;
	}

	RE::BSEventNotifyControl ProcessEvent(
		const RE::MenuOpenCloseEvent* a_event,
		RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
	{
		if (!a_event || a_event->menuName != RE::DialogueMenu::MENU_NAME) {
			return RE::BSEventNotifyControl::kContinue;
		}

		if (!a_event->opening) {
			auto npc = g_currentSpeaker.get();
			g_currentSpeaker.reset();
			if (npc) {
				EndDialogue(npc.get());
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		const auto topicManager = RE::MenuTopicManager::GetSingleton();
		if (!topicManager) return RE::BSEventNotifyControl::kContinue;

		const auto speaker = topicManager->speaker.get();
		if (!speaker) return RE::BSEventNotifyControl::kContinue;

		auto* npc = speaker->As<RE::Actor>();
		if (!npc) return RE::BSEventNotifyControl::kContinue;

		auto* base = npc->GetActorBase();
		if (!base || (g_onlyFemale && base->GetSex() != RE::SEX::kFemale) || npc->IsChild()) {
			return RE::BSEventNotifyControl::kContinue;
		}

		// If a previous speaker is still tracked (close event never arrived), clean them up first
		if (auto prev = g_currentSpeaker.get(); prev && prev.get() != npc) {
			EndDialogue(prev.get());
		}

		RemoveTongueCopies(npc, nullptr);

		g_currentSpeaker = npc->GetHandle();
		BeginDialogue(npc);

		return RE::BSEventNotifyControl::kContinue;
	}
};

void LoadSettings()
{
	CSimpleIniA ini;
	ini.SetUnicode();

	const auto* plugin = SKSE::PluginDeclaration::GetSingleton();
	const std::string path = std::string("Data/SKSE/Plugins/") + std::string(plugin->GetName()) + ".ini";
	ini.LoadFile(path.c_str());

	g_chanceToActivate = static_cast<float>(ini.GetDoubleValue("General", "fChanceToActivate", 20.0));
	g_onlyFemale = ini.GetBoolValue("General", "bOnlyFemale", true);
	g_unequipSlotOnAhegaoStart = ini.GetBoolValue("General", "bUnequipSlotOnAhegaoStart", true);
}

void OnDataLoaded()
{
	const auto ui = RE::UI::GetSingleton();
	if (ui) {
		ui->AddEventSink<RE::MenuOpenCloseEvent>(DialogueEventSink::GetSingleton());
		SKSE::log::info("Registered MenuOpenCloseEvent sink.");
	}
	else {
		SKSE::log::error("Could not get RE::UI singleton!");
	}

	auto* dataHandler = RE::TESDataHandler::GetSingleton();
	if (!dataHandler) {
		SKSE::log::error("DataHandler not found !");
		return;
	}

	struct ArmorEntry {
		RE::FormID formID;
		const char* pluginName;
	};

	const std::vector<ArmorEntry> armorList = {
		{ 0x000D6C, "Tongues.esp" },
		{ 0x000D6D, "Tongues.esp" },
		{ 0x000D6E, "Tongues.esp" },
		{ 0x000D6F, "Tongues.esp" },
		{ 0x000D70, "Tongues.esp" },
		{ 0x000D71, "Tongues.esp" },
		{ 0x000D72, "Tongues.esp" },
		{ 0x000D73, "Tongues.esp" },
		{ 0x000D74, "Tongues.esp" },
		{ 0x000D75, "Tongues.esp" },
	};

	g_armors.clear();

	for (const auto& entry : armorList) {
		auto* armor = dataHandler->LookupForm<RE::TESObjectARMO>(entry.formID, entry.pluginName);
		if (armor) {
			g_armors.push_back(armor);
			SKSE::log::info("Tongue loaded : {} ({:x} in {})", armor->GetName(), entry.formID, entry.pluginName);
		}
		else {
			SKSE::log::error("Tongue not found : {:x} in {}", entry.formID, entry.pluginName);
		}
	}

	if (g_armors.empty()) {
		SKSE::log::error("No Tongue loaded, the mod won't work.");
	}
}

void MessageHandler(SKSE::MessagingInterface::Message* a_msg)
{
	switch (a_msg->type) {
	case SKSE::MessagingInterface::kDataLoaded:
		OnDataLoaded();
		break;
	case SKSE::MessagingInterface::kPreLoadGame:
	case SKSE::MessagingInterface::kNewGame:
		StopAll();
		break;
	case SKSE::MessagingInterface::kPostLoadGame:
		CleanupLoadedActors();
		break;
	default:
		break;
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* skse)
{
	SKSE::Init(skse);
	LoadSettings();

	auto messaging = SKSE::GetMessagingInterface();
	if (!messaging->RegisterListener("SKSE", MessageHandler)) {
		return false;
	}

	return true;
}