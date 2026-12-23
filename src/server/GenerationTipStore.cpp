#include "server/GenerationTipStore.h"
#include "server/NodeFile.h"

#include <algorithm>

namespace pp::ledger {

GenerationTipStore::GenerationTipStore(Chain& chain, std::string path) : chain_(chain), path_(std::move(path)) {
  redirectLogger("GenerationTipStore");
}

GenerationTipStore::Roe<void> GenerationTipStore::load() {
  pending_.reset();
  auto read = node_file::readIfExists(path_);
  if (!read) {
    return Error(E_IO, read.error().message);
  }
  if (!read.value()) {
    return {};
  }
  stored_ = true;
  Client::SignedTip tip;
  if (!tip.ltsFromString(*read.value())) {
    return Error(E_IO, path_ + " is not a signed tip");
  }
  if (!chain_.getAuthority().has_value()) {
    log().info << "Holding the stored generation tip until the chain has its first block";
    pending_ = std::move(tip);
    return {};
  }
  offerStored(tip);
  return {};
}

void GenerationTipStore::retryPending() {
  if (!pending_ || !chain_.getAuthority().has_value()) {
    return;
  }
  const Client::SignedTip tip = std::move(*pending_);
  pending_.reset();
  offerStored(tip);
}

void GenerationTipStore::offerStored(const Client::SignedTip& tip) {
  auto offered = chain_.offerGenerationTip(tip);
  if (!offered) {
    log().warning << "Dropping the stored generation tip: " << offered.error().message;
    remove();
  } else if (!offered.value()) {
    log().info << "The stored generation tip (beacon generation " << tip.generation
               << ") is not of the highest generation known now: removing it";
    remove();
  } else {
    log().info << "Holding beacon generation " << tip.generation << "'s tip at block " << tip.height << " (stored)";
  }
}

bool GenerationTipStore::note(const Client::SignedTip& tip, const std::string& from) {
  if (!chain_.getAuthority().has_value()) {
    return false; // no block yet: nothing to verify it against
  }
  auto offered = chain_.offerGenerationTip(tip);
  if (!offered) {
    if (const std::string bytes = tip.ltsToString();
        std::find(refused_.begin(), refused_.end(), bytes) == refused_.end()) {
      refused_.push_back(bytes);
      if (refused_.size() > kRefusedKept) {
        refused_.pop_front();
      }
      log().warning << "Generation tip from " << from << " not kept: " << offered.error().message;
    }
    return false;
  }
  if (!offered.value()) {
    return false;
  }
  pending_.reset();
  if (auto written = node_file::replace(path_, tip.ltsToString()); !written) {
    // Kept in memory: a restart loses the bound until a tip is read again; say so loudly.
    log().error << "Holding the generation tip in memory only: " << written.error().message;
  } else {
    stored_ = true;
  }
  return true;
}

void GenerationTipStore::refresh() {
  if (stored_ && !pending_ && !chain_.generationTip().has_value()) {
    remove();
  }
}

void GenerationTipStore::remove() {
  if (auto removed = node_file::remove(path_); !removed) {
    log().warning << removed.error().message;
    return;
  }
  stored_ = false;
}

} // namespace pp::ledger
