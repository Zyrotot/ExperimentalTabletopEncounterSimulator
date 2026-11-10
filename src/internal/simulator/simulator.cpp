// -----------------------------------------------------------------------------
// | @file      simulator.cpp
// | @author    Zyrotot
// | @project   ETTES (2026)
// -----------------------------------------------------------------------------

#include "internal/simulator/simulator.h"

#include <algorithm>
#include <future>  // NOLINT
#include <iomanip>
#include <iostream>
#include <numeric>
#include <string>
#include <thread>  // NOLINT

#include "internal/dice_rolls/roller.h"
#include "internal/engine/combat_engine.h"
#include "internal/engine/director.h"
#include "internal/engine/encounter.h"
#include "internal/entities/i_entity.h"
#include "internal/factory/i_factory.h"
#include "internal/logging/log_manager.h"

constexpr int kDefaultMaxWaves = 75;

namespace ettes {
namespace simulator {

void SimulationResults::Print() const {
  const bool endurance = (mode == config::SimulationMode::Endurance);
  const std::string unit = endurance ? "enemies" : "waves";

  std::cout
      << "\n============================================================\n";
  std::cout << "  Simulation Results";
  switch (mode) {
    case config::SimulationMode::Endurance:
      std::cout << "  [Endurance]";
      break;
    case config::SimulationMode::Scaling:
      std::cout << "  [Scaling]";
      break;
    case config::SimulationMode::EnduranceScaling:
      std::cout << "  [Endurance Scaling]";
      break;
  }
  std::cout << "\n";
  std::cout << "============================================================\n";
  std::cout << "  Runs          : " << num_simulations << "\n";
  std::cout << std::fixed << std::setprecision(2);
  std::cout << "  Avg " << unit << std::string(10 - unit.size(), ' ') << ": "
            << average << "\n";
  std::cout << "  Min " << unit << std::string(10 - unit.size(), ' ') << ": "
            << min_wave << "\n";
  std::cout << "  Max " << unit << std::string(10 - unit.size(), ' ') << ": "
            << max_wave << "\n";
  std::cout << "\n  Distribution (" << unit << " -> number of runs):\n";
  std::cout << "  ----------------------------------------------------------\n";
  for (const auto& [wave, count] : wave_distribution) {
    double pct = 100.0 * static_cast<double>(count) /
                 static_cast<double>(num_simulations);
    std::cout << "    " << std::setw(7) << wave << "  : " << std::setw(5)
              << count << " runs  (" << std::setw(6) << std::setprecision(2)
              << pct << "%)\n";
  }
  std::cout
      << "============================================================\n\n";
}

Simulator::Simulator(std::unique_ptr<factory::IFactory> entity_factory,
                     std::shared_ptr<dice_rolls::Roller> roller,
                     config::SimulationMode mode, int max_waves)
    : entity_factory_(std::move(entity_factory)),
      roller_(roller),
      mode_(mode),
      max_waves_(max_waves > 0 ? max_waves : kDefaultMaxWaves),
      logger_(logging::LogManager::GetLogger("simulator")) {
}

SimulationResults Simulator::Run(int num_simulations,
                                 unsigned int num_threads) const {
  if (num_threads == 0) {
    num_threads = std::max(
        1u, static_cast<unsigned int>(std::thread::hardware_concurrency()));
  }

  num_threads =
      std::min(num_threads, static_cast<unsigned int>(num_simulations));

  const int base = num_simulations / static_cast<int>(num_threads);
  const int remainder = num_simulations % static_cast<int>(num_threads);

  std::vector<std::future<std::vector<int>>> futures;
  futures.reserve(num_threads);

  for (unsigned int t = 0; t < num_threads; ++t) {
    const int count = base + (static_cast<int>(t) < remainder ? 1 : 0);

    futures.emplace_back(std::async(std::launch::async, [this, count]() {
      std::vector<int> results;
      results.reserve(static_cast<std::size_t>(count));

      for (int sim = 0; sim < count; ++sim) {
        switch (mode_) {
          case config::SimulationMode::Endurance:
            results.push_back(RunEndurance(roller_));
            break;
          case config::SimulationMode::Scaling:
            results.push_back(RunScaling(roller_));
            break;
          case config::SimulationMode::EnduranceScaling:
            results.push_back(RunEnduranceScaling(roller_));
            break;
        }
      }
      return results;
    }));
  }

  SimulationResults results;
  results.mode = mode_;
  results.num_simulations = num_simulations;
  results.max_waves_cleared.reserve(static_cast<std::size_t>(num_simulations));

  for (auto& f : futures) {
    for (const int v : f.get()) {
      results.max_waves_cleared.push_back(v);
      results.wave_distribution[v]++;
    }
  }

  const auto& waves = results.max_waves_cleared;
  results.min_wave = *std::min_element(waves.begin(), waves.end());
  results.max_wave = *std::max_element(waves.begin(), waves.end());
  results.average =
      static_cast<double>(std::accumulate(waves.begin(), waves.end(), 0)) /
      static_cast<double>(num_simulations);

  return results;
}

bool Simulator::RunWave(
    int wave, std::vector<std::unique_ptr<entities::IEntity>>& player_side,
    std::shared_ptr<dice_rolls::Roller> roller) const {
  std::vector<std::unique_ptr<entities::IEntity>> enemies;
  enemies.reserve(static_cast<std::size_t>(wave));
  for (int i = 0; i < wave; ++i) {
    enemies.push_back(entity_factory_->CreateMonster());
  }

  engine::CombatEngine combat_engine(roller);

  engine::Encounter encounter(std::move(player_side), std::move(enemies));
  engine::Director director(&encounter, &combat_engine);

  director.RunEncounter();

  bool side_a_alive = encounter.HasLivingEntitiesOnSideA();

  player_side = encounter.ReleaseSideA();

  return side_a_alive;
}

int Simulator::RunScaling(std::shared_ptr<dice_rolls::Roller> roller) const {
  int waves_cleared = 0;

  for (int wave = 1; wave <= max_waves_; ++wave) {
    std::vector<std::unique_ptr<entities::IEntity>> player_side;
    player_side.push_back(entity_factory_->CreatePlayer());

    if (RunWave(wave, player_side, roller)) {
      waves_cleared = wave;
      if (wave == max_waves_) {
        logger_->Info("Wave cap ({}) reached — character wins!", max_waves_);
        break;
      }
      logger_->Info("Wave {} cleared.", wave);
    } else {
      logger_->Info("Lost on wave {}.", wave);
      break;
    }
  }

  return waves_cleared;
}

int Simulator::RunEndurance(std::shared_ptr<dice_rolls::Roller> roller) const {
  int enemies_defeated = 0;

  std::vector<std::unique_ptr<entities::IEntity>> player_side;
  player_side.push_back(entity_factory_->CreatePlayer());

  for (int i = 1; i <= max_waves_; ++i) {
    if (RunWave(1, player_side, roller)) {
      enemies_defeated++;
    } else {
      logger_->Info("Endurance: defeated {} enemies before falling.",
                    enemies_defeated);
      break;
    }

    if (enemies_defeated >= max_waves_) {
      logger_->Info("Endurance: cap ({}) reached!", max_waves_);
      break;
    }

    logger_->Debug("Endurance: enemy {} defeated.", enemies_defeated);
  }

  return enemies_defeated;
}

int Simulator::RunEnduranceScaling(
    std::shared_ptr<dice_rolls::Roller> roller) const {
  int waves_cleared = 0;

  std::vector<std::unique_ptr<entities::IEntity>> player_side;
  player_side.push_back(entity_factory_->CreatePlayer());

  for (int i = 1; i <= max_waves_; ++i) {
    if (RunWave(i, player_side, roller)) {
      waves_cleared++;
    } else {
      logger_->Info(
          "Endurance scaling: defeated {} waves continuously before falling.",
          waves_cleared);
      break;
    }

    if (waves_cleared >= max_waves_) {
      logger_->Info("Endurance scaling: cap ({}) reached!", max_waves_);
      break;
    }

    logger_->Debug("Endurance scaling: wave {} defeated.", waves_cleared);
  }

  return waves_cleared;
}

}  // namespace simulator
}  // namespace ettes
