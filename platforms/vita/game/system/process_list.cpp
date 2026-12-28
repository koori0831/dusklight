#include <vita/process_list.hpp>

#include <vector>

#include "SSystem/SComponent/c_tag.h"
#include "f_op/f_op_actor.h"
#include "f_op/f_op_actor_tag.h"
#include "f_pc/f_pc_base.h"
#include "f_pc/f_pc_layer.h"
#include "f_pc/f_pc_searcher.h"

namespace vita {
namespace {

struct Entry {
    base_process_class* process;
    fpc_ProcID id;
    s16 name;
};

class ProcessList {
public:
    explicit ProcessList(void (*collect)(std::vector<Entry>&)) : mCollect(collect) {}

    void change() noexcept { mStale = true; }

    template <typename Wanted>
    void* judge(JudgeFunction function, void* data, Wanted&& wanted) {
        // A list that somebody runs through stays as it is
        std::vector<Entry> own;
        const std::vector<Entry>* entries = &mEntries;
        if (mStale) {
            if (mUsers == 0) {
                mStale = false;
                mEntries.clear();
                mCollect(mEntries);
            } else {
                mCollect(own);
                entries = &own;
            }
        }
        const struct User {
            u32& users;
            explicit User(u32& u) : users(u) { users++; }
            ~User() { users--; }
        } user(mUsers);
        const Entry* const end = entries->data() + entries->size();
        for (const Entry* entry = entries->data(); entry != end; entry++) {
            if (!wanted(*entry)) {
                continue;
            }
            if (end - entry > Ahead) {
                const auto* const next = reinterpret_cast<const u8*>(entry[Ahead].process);
                __builtin_prefetch(next);
                __builtin_prefetch(next + offsetof(fopAc_ac_c, actor_type));
            }
            // The call before could have removed it
            if (mStale && !cTg_IsUse(&entry->process->layer_tag.create_tag)) {
                continue;
            }
            if (void* const result = function(entry->process, data)) {
                return result;
            }
        }
        return nullptr;
    }

    void* judge(JudgeFunction function, void* data) {
        if (function == &fpcSch_JudgeByID) {
            return judge(function, data, [id = *static_cast<const fpc_ProcID*>(data)](const Entry& entry) { return entry.id == id; });
        }
        if (function == &fpcSch_JudgeForPName) {
            return judge(function, data, [name = *static_cast<const s16*>(data)](const Entry& entry) { return entry.name == name; });
        }
        return judge(function, data, [](const Entry&) { return true; });
    }

private:
    static constexpr int Ahead = 3;
    void (*mCollect)(std::vector<Entry>&);
    std::vector<Entry> mEntries;
    bool mStale = true;
    u32 mUsers = 0;
};

void add_list(std::vector<Entry>& entries, const node_list_class& list) {
    for (const node_class* node = list.mpHead; node != nullptr; node = node->mpNextNode) {
        auto* const process = static_cast<base_process_class*>(reinterpret_cast<const create_tag_class*>(node)->mpTagData);
        entries.push_back({process, process->id, process->name});
    }
}

ProcessList s_processes([](std::vector<Entry>& entries) {
    for (const auto* layer = fpcLy_RootLayer(); layer != nullptr; layer = reinterpret_cast<const layer_class*>(layer->node.mpNextNode)) {
        for (int i = 0; i < layer->node_tree.mNumLists; i++) {
            add_list(entries, layer->node_tree.mpLists[i]);
        }
    }
});

ProcessList s_actors([](std::vector<Entry>& entries) { add_list(entries, g_fopAcTg_Queue); });

}  // namespace

void processes_changed() noexcept {
    s_processes.change();
}

void actors_changed() noexcept {
    s_actors.change();
}

void* judge_processes(JudgeFunction judge, void* data) {
    return s_processes.judge(judge, data);
}

void* judge_actors(JudgeFunction judge, void* data) {
    return s_actors.judge(judge, data);
}

void* judge_named_processes(s16 name, JudgeFunction judge, void* data) {
    return s_processes.judge(judge, data, [name](const Entry& entry) { return entry.name == name; });
}

}  // namespace vita
