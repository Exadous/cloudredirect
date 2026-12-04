#pragma once
#include "batch_tracker.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

// An upload batch that Steam handed over but that has not reached the cloud yet:
// the provider rejected the blobs, or the state publish never landed. Steam
// records the batch's change number as synced at BeginAppUploadBatch, whatever
// CompleteAppUploadBatch answers, so the cloud must eventually hold exactly
// these files at that number. Until it does, an older cloud copy must never be
// served back to Steam, or Steam replaces the newer local save with it.
//
// One record per account/app, persisted next to the pending-ops journal so a
// Steam restart keeps retrying. Later failed batches fold into it.
namespace UnpushedBatch {

struct Record {
    uint64_t cn = 0;                     // change number Steam recorded for the batch
    std::optional<uint64_t> buildId;     // app build ID to publish (nullopt: keep cloud's)
    std::unordered_map<std::string, CloudIntercept::UploadFileMeta> uploads;
    std::unordered_map<std::string, uint32_t> platforms;   // filename -> platforms_to_sync
    std::unordered_set<std::string> deletes;
};

void Init(const std::string& storageRoot);

std::optional<Record> Load(uint32_t accountId, uint32_t appId);
bool Exists(uint32_t accountId, uint32_t appId);
bool Save(uint32_t accountId, uint32_t appId, const Record& record);

// Remove the record only if it describes change number `cn` or older, so a newer
// failed batch recorded meanwhile survives a slower retry finishing.
void ClearIfAtMost(uint32_t accountId, uint32_t appId, uint64_t cn);

// `newer` on top of `older`: newer uploads and deletes win, the higher CN and the
// newer build ID are kept.
Record Merge(const Record& older, const Record& newer);

// Merge `record` into the stored one (if any) and save the result.
bool SaveMerged(uint32_t accountId, uint32_t appId, const Record& record);

} // namespace UnpushedBatch
