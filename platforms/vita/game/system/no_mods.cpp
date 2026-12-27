// Answers of the mod services to the game when no mod is loaded. The game asks them in many places.
// The mod loader of the desktop build runs native code of the mods, which the console cannot.
#include "dusk/mods/loader/loader.hpp"
#include "dusk/mods/loader/native_module.hpp"

#include "dusk/logging.h"
#include "dusk/mods/svc/actor.hpp"
#include "dusk/mods/svc/audio_res/bst.hpp"
#include "dusk/mods/svc/audio_res/wsys.hpp"
#include "dusk/mods/svc/save.hpp"
#include "dusk/mods/svc/stage.hpp"
#include "dusk/camera_operators.hpp"
#include "dusk/texture_replacements.hpp"

#include <aurora/texture.hpp>

namespace dusk::mods {

ModLoader& ModLoader::instance() {
    static ModLoader loader;
    return loader;
}
void ModLoader::tick() {}

loader::NativeModule::~NativeModule() = default;

LoadedMod* mod_from_context(ModContext*) { return nullptr; }
void fail_mod(LoadedMod&, ModResult, std::string_view message) { DuskLog.error("mod: {}", message); }
bool camera_run_operators(dCamera_c*) { return false; }

namespace svc {

void save_slot_new(uint32_t) {}
void save_slot_loaded(uint32_t) {}
void save_slot_written(uint32_t) {}
void save_slot_copied(uint32_t, uint32_t) {}
void save_slot_erased(uint32_t) {}
void save_no_slot() {}

/** True keeps the actor. */
bool stage_apply_actor_edits(void*, void*, size_t, int8_t) { return true; }
void stage_create_new_actors(int8_t, void (*)(void*, const void*, size_t), void*) {}

process_profile_definition* actor_impl::get_profile_from_proc_name(s16) { return nullptr; }
dStage_objectNameInf* actor_impl::get_stageinfo_from_full_name(const std::string&) { return nullptr; }
const char* actor_impl::get_full_name_from_proc_name(s16) { return ""; }

namespace audio_res {
std::shared_ptr<bst::SoundTableReplacementSlot> bst::get_override_for(JAISoundID) { return nullptr; }
std::shared_ptr<bst::SoundEffectReplacementSlot> bst::get_override_for_se(JAISoundID) { return nullptr; }
std::shared_ptr<bst::StreamReplacementSlot> bst::get_override_for_stream(JAISoundID) { return nullptr; }

wsys::AudioWaveReplacementValue::~AudioWaveReplacementValue() = default;
const JASWaveInfo* wsys::AudioWaveReplacementValue::getWaveInfo() const { return &wave_info; }
intptr_t wsys::AudioWaveReplacementValue::getWavePtr() const { return 0; }
void const* wsys::AudioWaveReplacementValue::getAramBaseAddress() const { return nullptr; }
std::unique_ptr<JASSampleDataReference> wsys::AudioWaveReplacementValue::getSampleReference() const {
    return nullptr;
}

absl::flat_hash_map<wsys::AudioWaveKey, wsys::AudioWaveReplacementValue> wsys::s_replacements;
std::mutex wsys::s_replacements_mutex;
}  // namespace audio_res

}  // namespace svc
}  // namespace dusk::mods

namespace dusk::texture_replacements {
void reload() {}
void shutdown() {}
}  // namespace dusk::texture_replacements

namespace aurora::texture {
ReplacementRegistration register_replacement(ReplacementKey, RawTextureReplacement, ReplacementOptions) { return {}; }
void unregister_replacement(const ReplacementRegistration&) {}
bool has_replacement(const GXTexObj*, const GXTlutObj*) { return false; }
}  // namespace aurora::texture
