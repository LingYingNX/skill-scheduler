#include "core/SkillCatalog.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <map>
#include <set>
#include <system_error>

#include "core/PathUtils.h"
#include "core/SkillParser.h"

namespace skillbox {
namespace {

bool IsReparseDirectory(const std::filesystem::path& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::string Trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

int CategoryRank(
    const std::vector<CategoryDefinition>& definitions,
    const std::string& category) {
    const auto found = std::find_if(
        definitions.begin(), definitions.end(),
        [&](const CategoryDefinition& definition) { return definition.id == category; });
    return found == definitions.end()
               ? static_cast<int>(definitions.size())
               : static_cast<int>(std::distance(definitions.begin(), found));
}

std::string LowerAscii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

std::string MakeSignature(const CatalogSnapshot& snapshot) {
    std::string signature;
    for (const RootStatus& root : snapshot.roots) {
        signature += "R|" + PathKey(root.path) + "|" +
                     (root.available ? "1" : "0") + "\n";
    }
    for (const SkillEntry& skill : snapshot.skills) {
        signature += "S|" + PathKey(skill.path) + "|" + skill.name + "|" +
                     skill.description + "|" + skill.category + "|" + skill.warning + "\n";
    }
    return signature;
}

}  // namespace

const CategoryDefinition* FindCategory(
    const AppConfig& config,
    std::string_view categoryId) {
    const auto found = std::find_if(
        config.categoryDefinitions.begin(), config.categoryDefinitions.end(),
        [&](const CategoryDefinition& definition) { return definition.id == categoryId; });
    return found == config.categoryDefinitions.end() ? nullptr : &*found;
}

CatalogSnapshot ScanSkills(
    const std::vector<std::string>& roots,
    const std::unordered_map<std::string, std::string>& categories,
    const std::vector<CategoryDefinition>& definitions,
    const std::vector<std::string>& skillOrder) {
    CatalogSnapshot snapshot;
    std::set<std::string> seen;
    const std::vector<std::string> normalizedRoots = DeduplicatePaths(roots);
    std::unordered_map<std::string, std::string> categoryByKey;
    for (const auto& [path, category] : categories) {
        categoryByKey[PathKey(path)] = category;
    }

    for (const std::string& rootText : normalizedRoots) {
        RootStatus root;
        root.path = rootText;
        const std::filesystem::path rootPath = Utf8ToWide(rootText);

        std::error_code error;
        root.available = std::filesystem::is_directory(rootPath, error);
        if (!root.available) {
            root.error = error ? error.message() : "path is unavailable";
            snapshot.roots.push_back(std::move(root));
            continue;
        }
        snapshot.roots.push_back(root);

        const auto loadSkillFile = [&](const std::filesystem::path& skillFile) {
            const std::string normalized = NormalizePath(skillFile);
            const std::string key = PathKey(normalized);
            if (normalized.empty() || seen.contains(key)) {
                return;
            }
            seen.insert(key);

            const ParsedSkill parsed = ParseSkillFile(skillFile);
            if (!parsed.ok) {
                return;
            }

            SkillEntry skill;
            skill.path = normalized;
            skill.root = rootText;
            skill.name = parsed.name;
            skill.command = "/" + parsed.name;
            skill.description = parsed.description;
            skill.warning = parsed.warning;
            if (const auto found = categoryByKey.find(key); found != categoryByKey.end()) {
                const bool valid = std::any_of(
                    definitions.begin(), definitions.end(),
                    [&](const CategoryDefinition& definition) {
                        return definition.id == found->second;
                    });
                if (valid) {
                    skill.category = found->second;
                }
            }
            snapshot.skills.push_back(std::move(skill));
        };

        std::filesystem::recursive_directory_iterator iterator(
            rootPath, std::filesystem::directory_options::skip_permission_denied, error);
        const std::filesystem::recursive_directory_iterator end;
        for (; !error && iterator != end; iterator.increment(error)) {
            const bool symlink = iterator->is_symlink(error);
            const bool linkedDirectory =
                IsReparseDirectory(iterator->path()) ||
                (symlink && iterator->is_directory(error));
            if (symlink || linkedDirectory) {
                if (linkedDirectory) {
                    const std::filesystem::path linkedSkill = iterator->path() / L"SKILL.md";
                    std::error_code linkedError;
                    if (std::filesystem::is_regular_file(linkedSkill, linkedError) &&
                        !linkedError) {
                        loadSkillFile(linkedSkill);
                    }
                    iterator.disable_recursion_pending();
                }
                error.clear();
                continue;
            }
            if (iterator.depth() >= kMaxSkillDepth && iterator->is_directory(error)) {
                iterator.disable_recursion_pending();
            }
            if (!iterator->is_regular_file(error)) {
                continue;
            }
            if (LowerAscii(iterator->path().filename().string()) != "skill.md") {
                continue;
            }
            loadSkillFile(iterator->path());
        }
        if (error) {
            snapshot.complete = false;
        }
    }

    std::unordered_map<std::string, std::size_t> orderRanks;
    for (std::size_t index = 0; index < skillOrder.size(); ++index) {
        orderRanks.emplace(PathKey(skillOrder[index]), index);
    }
    const std::size_t unorderedRank = std::numeric_limits<std::size_t>::max();
    std::sort(
        snapshot.skills.begin(),
        snapshot.skills.end(),
        [&](const SkillEntry& left, const SkillEntry& right) {
            const int leftCategoryRank = CategoryRank(definitions, left.category);
            const int rightCategoryRank = CategoryRank(definitions, right.category);
            if (leftCategoryRank != rightCategoryRank) {
                return leftCategoryRank < rightCategoryRank;
            }
            const auto leftOrder = orderRanks.find(PathKey(left.path));
            const auto rightOrder = orderRanks.find(PathKey(right.path));
            const std::size_t leftRank =
                leftOrder == orderRanks.end() ? unorderedRank : leftOrder->second;
            const std::size_t rightRank =
                rightOrder == orderRanks.end() ? unorderedRank : rightOrder->second;
            if (leftRank != rightRank) {
                return leftRank < rightRank;
            }
            const std::string leftName = LowerAscii(left.name);
            const std::string rightName = LowerAscii(right.name);
            if (leftName != rightName) {
                return leftName < rightName;
            }
            return PathKey(left.path) < PathKey(right.path);
        });

    snapshot.signature = MakeSignature(snapshot);
    return snapshot;
}

bool SetSkillCategory(
    AppConfig& config,
    const std::string& path,
    const std::string& category) {
    if (!FindCategory(config, category)) {
        return false;
    }
    const std::string normalized = NormalizePathUtf8(path);
    if (normalized.empty()) {
        return false;
    }
    config.categories[normalized] = category;
    return true;
}

bool ReorderSkill(
    AppConfig& config,
    const CatalogSnapshot& snapshot,
    const std::string& path,
    const std::string& targetPath,
    bool after) {
    if (path.empty() || targetPath.empty() || PathKey(path) == PathKey(targetPath)) {
        return false;
    }
    const auto moving = std::find_if(
        snapshot.skills.begin(), snapshot.skills.end(),
        [&](const SkillEntry& skill) { return skill.path == path; });
    const auto target = std::find_if(
        snapshot.skills.begin(), snapshot.skills.end(),
        [&](const SkillEntry& skill) { return skill.path == targetPath; });
    if (moving == snapshot.skills.end() || target == snapshot.skills.end() ||
        moving->category != target->category) {
        return false;
    }

    std::vector<std::string> orderedPaths;
    orderedPaths.reserve(snapshot.skills.size());
    for (const SkillEntry& skill : snapshot.skills) {
        orderedPaths.push_back(skill.path);
    }
    orderedPaths.erase(
        std::remove(orderedPaths.begin(), orderedPaths.end(), path),
        orderedPaths.end());
    const auto targetPosition =
        std::find(orderedPaths.begin(), orderedPaths.end(), targetPath);
    if (targetPosition == orderedPaths.end()) {
        return false;
    }
    orderedPaths.insert(targetPosition + (after ? 1 : 0), path);
    config.skillOrder = std::move(orderedPaths);
    return true;
}

bool RenameCategory(
    AppConfig& config,
    const std::string& id,
    const std::string& name) {
    const std::string trimmed = Trim(name);
    if (trimmed.empty() || trimmed.size() > 24) {
        return false;
    }
    const bool duplicate = std::any_of(
        config.categoryDefinitions.begin(), config.categoryDefinitions.end(),
        [&](const CategoryDefinition& definition) {
            return definition.id != id && definition.name == trimmed;
        });
    if (duplicate) {
        return false;
    }
    const auto found = std::find_if(
        config.categoryDefinitions.begin(), config.categoryDefinitions.end(),
        [&](const CategoryDefinition& definition) { return definition.id == id; });
    if (found == config.categoryDefinitions.end()) {
        return false;
    }
    found->name = trimmed;
    return true;
}

bool AddCategory(AppConfig& config, const std::string& name, std::string* newId) {
    const std::string trimmed = Trim(name);
    if (trimmed.empty() || trimmed.size() > 24) {
        return false;
    }
    const bool duplicate = std::any_of(
        config.categoryDefinitions.begin(), config.categoryDefinitions.end(),
        [&](const CategoryDefinition& definition) { return definition.name == trimmed; });
    if (duplicate) {
        return false;
    }

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    std::string id = "custom-" + std::to_string(stamp);
    while (FindCategory(config, id)) {
        id.push_back('x');
    }
    config.categoryDefinitions.push_back({id, trimmed});
    if (newId) {
        *newId = id;
    }
    return true;
}

bool DeleteCategory(AppConfig& config, const std::string& id) {
    if (id == "other") {
        return false;
    }
    const auto found = std::find_if(
        config.categoryDefinitions.begin(), config.categoryDefinitions.end(),
        [&](const CategoryDefinition& definition) { return definition.id == id; });
    if (found == config.categoryDefinitions.end()) {
        return false;
    }
    config.categoryDefinitions.erase(found);
    config.ui.collapsedCategories.erase(
        std::remove(
            config.ui.collapsedCategories.begin(),
            config.ui.collapsedCategories.end(),
            id),
        config.ui.collapsedCategories.end());
    for (auto iterator = config.categories.begin(); iterator != config.categories.end();) {
        iterator = iterator->second == id ? config.categories.erase(iterator)
                                          : std::next(iterator);
    }
    return true;
}

bool ReorderCategories(
    AppConfig& config,
    const std::vector<std::string>& orderedIds) {
    if (orderedIds.size() != config.categoryDefinitions.size()) {
        return false;
    }
    std::vector<CategoryDefinition> reordered;
    reordered.reserve(orderedIds.size());
    std::set<std::string> seen;
    for (const std::string& id : orderedIds) {
        const auto found = std::find_if(
            config.categoryDefinitions.begin(), config.categoryDefinitions.end(),
            [&](const CategoryDefinition& definition) { return definition.id == id; });
        if (found == config.categoryDefinitions.end() || !seen.insert(id).second) {
            return false;
        }
        reordered.push_back(*found);
    }
    config.categoryDefinitions = std::move(reordered);
    return true;
}

bool ReconcileCatalogConfig(AppConfig& config, const CatalogSnapshot& snapshot) {
    if (!snapshot.complete) {
        return false;
    }
    bool changed = false;
    std::set<std::string> discovered;
    for (const SkillEntry& skill : snapshot.skills) {
        discovered.insert(PathKey(skill.path));
    }

    /* 旧配置可能写的是软链接路径；规范化后和扫描出的真实路径就能对上 */
    auto remappedPath = [&](const std::string& path) -> std::string {
        const std::string canonical = NormalizePathUtf8(path);
        if (canonical.empty() || PathKey(canonical) == PathKey(path)) {
            return {};
        }
        const auto found = std::find_if(
            snapshot.skills.begin(), snapshot.skills.end(),
            [&](const SkillEntry& skill) {
                return PathKey(skill.path) == PathKey(canonical);
            });
        return found == snapshot.skills.end() ? std::string{} : found->path;
    };

    auto remapKeys = [&](auto& map) {
        std::vector<std::pair<std::string, std::string>> moves;
        for (const auto& [key, value] : map) {
            const std::string target = remappedPath(key);
            if (!target.empty()) {
                moves.emplace_back(key, target);
            }
        }
        for (const auto& [from, to] : moves) {
            auto node = map.extract(from);
            node.key() = to;
            map.insert(std::move(node));
            changed = true;
        }
    };
    remapKeys(config.categories);
    remapKeys(config.translations);
    remapKeys(config.translationsEn);
    remapKeys(config.notes);

    auto directoryName = [](std::string_view path) -> std::string {
        const std::filesystem::path file = Utf8ToWide(path);
        return WideToUtf8(file.parent_path().filename().wstring());
    };

    /* 换到另一技能根时扫描路径会变；按 name 或目录名迁移记录，旧文件删了也能接上 */
    auto matchMovedSkill = [&](std::string_view name,
                               std::string_view description,
                               std::string_view referencePath) -> std::string {
        if (name.empty()) {
            return {};
        }
        std::vector<const SkillEntry*> matches;
        for (const SkillEntry& skill : snapshot.skills) {
            if (skill.name == name || directoryName(skill.path) == name) {
                matches.push_back(&skill);
            }
        }
        const std::string referenceDir =
            referencePath.empty() ? std::string{} : directoryName(referencePath);
        if (matches.size() > 1 && !referenceDir.empty()) {
            std::vector<const SkillEntry*> exactDirectory;
            for (const SkillEntry* skill : matches) {
                if (directoryName(skill->path) == referenceDir) {
                    exactDirectory.push_back(skill);
                }
            }
            if (!exactDirectory.empty()) {
                matches = std::move(exactDirectory);
            }
        }
        if (matches.empty() && !description.empty()) {
            for (const SkillEntry& skill : snapshot.skills) {
                if (skill.description == description) {
                    matches.push_back(&skill);
                }
            }
        }
        if (matches.size() > 1 && !description.empty()) {
            std::vector<const SkillEntry*> exactDescription;
            for (const SkillEntry* skill : matches) {
                if (skill->description == description) {
                    exactDescription.push_back(skill);
                }
            }
            if (!exactDescription.empty()) {
                matches = std::move(exactDescription);
            }
        }
        if (matches.size() > 1 && !referencePath.empty()) {
            const std::string reference = PathKey(referencePath);
            std::size_t best = 0;
            std::vector<const SkillEntry*> nearest;
            for (const SkillEntry* skill : matches) {
                const std::string candidate = PathKey(skill->path);
                const std::size_t limit =
                    std::min(reference.size(), candidate.size());
                std::size_t shared = 0;
                while (shared < limit && reference[shared] == candidate[shared]) {
                    ++shared;
                }
                if (shared > best) {
                    best = shared;
                    nearest = {skill};
                } else if (shared == best) {
                    nearest.push_back(skill);
                }
            }
            if (nearest.size() == 1) {
                return nearest.front()->path;
            }
        }
        return matches.size() == 1 ? matches.front()->path : std::string{};
    };

    auto remapMovedKeys = [&](auto& map) {
        struct OrphanKey {
            std::string path;
            std::string name;
            std::string description;
        };
        std::vector<OrphanKey> orphanKeys;
        for (const auto& [key, value] : map) {
            if (discovered.contains(PathKey(key))) {
                continue;
            }
            const ParsedSkill parsed = ParseSkillFile(Utf8ToWide(key));
            const std::string name =
                parsed.ok && !parsed.name.empty() ? parsed.name
                                                  : directoryName(key);
            if (!name.empty()) {
                orphanKeys.push_back(
                    {key, name, parsed.ok ? parsed.description : std::string{}});
            }
        }
        std::sort(
            orphanKeys.begin(),
            orphanKeys.end(),
            [](const OrphanKey& left, const OrphanKey& right) {
                return PathKey(left.path) < PathKey(right.path);
            });
        std::vector<std::pair<std::string, std::string>> moves;
        std::set<std::string> claimedTargets;
        for (const OrphanKey& orphan : orphanKeys) {
            const std::string target = matchMovedSkill(
                orphan.name, orphan.description, orphan.path);
            if (target.empty() || map.contains(target) ||
                !claimedTargets.insert(PathKey(target)).second) {
                continue;
            }
            moves.emplace_back(orphan.path, target);
        }
        for (const auto& [from, to] : moves) {
            auto node = map.extract(from);
            node.key() = to;
            map.insert(std::move(node));
            changed = true;
        }
    };
    remapMovedKeys(config.categories);
    remapMovedKeys(config.translations);
    remapMovedKeys(config.translationsEn);
    remapMovedKeys(config.notes);

    for (std::string& path : config.skillOrder) {
        if (!discovered.contains(PathKey(path))) {
            const ParsedSkill parsed = ParseSkillFile(Utf8ToWide(path));
            const std::string name =
                parsed.ok && !parsed.name.empty() ? parsed.name
                                                  : directoryName(path);
            const std::string target =
                matchMovedSkill(name, parsed.description, path);
            if (!target.empty() && !SamePath(target, path)) {
                path = target;
                changed = true;
                continue;
            }
        }
        const std::string target = remappedPath(path);
        if (!target.empty() && !SamePath(target, path)) {
            path = target;
            changed = true;
        }
    }
    std::set<std::string> orderedKeys;
    const std::size_t orderBefore = config.skillOrder.size();
    std::erase_if(config.skillOrder, [&](const std::string& path) {
        return !orderedKeys.insert(PathKey(path)).second;
    });
    if (config.skillOrder.size() != orderBefore) {
        changed = true;
    }

    auto shouldKeep = [&](const std::string& path) {
        if (discovered.contains(PathKey(path))) {
            return true;
        }
        for (const RootStatus& root : snapshot.roots) {
            if (!root.available && IsPathWithin(root.path, path)) {
                return true;
            }
        }
        /* 文件还在就保留分类等记录：路径对不上时也先不要删用户数据 */
        std::error_code error;
        return std::filesystem::is_regular_file(Utf8ToWide(path), error) && !error;
    };

    for (auto iterator = config.categories.begin(); iterator != config.categories.end();) {
        if (shouldKeep(iterator->first)) {
            iterator = std::next(iterator);
        } else {
            iterator = config.categories.erase(iterator);
            changed = true;
        }
    }
    for (auto iterator = config.translations.begin(); iterator != config.translations.end();) {
        if (shouldKeep(iterator->first)) {
            iterator = std::next(iterator);
        } else {
            iterator = config.translations.erase(iterator);
            changed = true;
        }
    }
    for (auto iterator = config.translationsEn.begin(); iterator != config.translationsEn.end();) {
        if (shouldKeep(iterator->first)) {
            iterator = std::next(iterator);
        } else {
            iterator = config.translationsEn.erase(iterator);
            changed = true;
        }
    }
    for (auto iterator = config.notes.begin(); iterator != config.notes.end();) {
        if (shouldKeep(iterator->first)) {
            iterator = std::next(iterator);
        } else {
            iterator = config.notes.erase(iterator);
            changed = true;
        }
    }
    const size_t keptOrderBefore = config.skillOrder.size();
    std::erase_if(
        config.skillOrder,
        [&](const std::string& path) { return !shouldKeep(path); });
    if (config.skillOrder.size() != keptOrderBefore) {
        changed = true;
    }
    return changed;
}

}  // namespace skillbox

