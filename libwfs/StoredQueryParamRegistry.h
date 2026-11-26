#pragma once

#include "ArrayParameterTemplate.h"  // IWYU pragma: keep (make_shared in templates)
#include "HandlerFactorySummary.h"
#include "RequestParameterMap.h"
#include "ScalarParameterTemplate.h"  // IWYU pragma: keep (make_shared in templates)
#include "StoredQueryConfig.h"
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <typeinfo>

namespace SmartMet
{
namespace Plugin
{
namespace WFS
{
class SupportsExtraHandlerParams;

/**
 *   @brief Virtual base class for implementing registry of stored query
 *          parameters
 */
class StoredQueryParamRegistry : public StoredQueryConfig::Wrapper
{
  struct ParamRecBase
  {
    std::string name;
    std::string type_name;
    std::string description;

    virtual ~ParamRecBase();
  };

  struct ScalarParameterRec : public ParamRecBase
  {
    std::shared_ptr<ScalarParameterTemplate> param_def;
    bool required = false;

     ~ScalarParameterRec() override;
  };

  struct ArrayParameterRec : public ParamRecBase
  {
    std::shared_ptr<ArrayParameterTemplate> param_def;
    std::size_t min_size = 0;
    std::size_t max_size = 0;
    std::size_t step = 0;

    ~ArrayParameterRec() override;
  };

 public:
  StoredQueryParamRegistry(StoredQueryConfig::Ptr config);

  ~StoredQueryParamRegistry() override;

  /**
   *   @brief Resolve provided stored query handler parameters from provided pre-processed
   *          query parameters and configuration.
   */
  std::shared_ptr<RequestParameterMap> resolve_handler_parameters(
      const RequestParameterMap& src, const SupportsExtraHandlerParams* extra_params = nullptr) const;

  /**
   *   @brief Check handler parameters which were not resolved here, such as the ones
   *          decoded from a feature ID, against the configuration
   *
   *   Parameters set by the configuration alone must have the configured values, values
   *   taken from stored query parameters must be within the limits of those, and arrays
   *   must have an allowed number of values. Throws when a parameter is not acceptable.
   */
  void check_handler_parameters(const RequestParameterMap& params,
                                const SupportsExtraHandlerParams* extra_params = nullptr) const;

  std::set<std::string> get_param_names() const;

  std::map<std::string, HandlerFactorySummary::ParamInfo> get_param_info() const;

  template <typename ParamType>
  void register_scalar_param(const std::string& name,
                             const std::string& description,
                             bool required = true,
			     bool silent = false);

  template <typename ParamType>
  void register_array_param(const std::string& name,
                            const std::string& description,
                            std::size_t min_size = 0,
                            std::size_t max_size = std::numeric_limits<uint16_t>::max(),
                            std::size_t step = 1,
			    bool silent = false);

  void register_scalar_param(const std::string& name,
                             const std::string& description,
                             std::shared_ptr<ScalarParameterTemplate> param_def,
                             bool required);

  void register_array_param(const std::string& name,
                            const std::string& description,
                            std::shared_ptr<ArrayParameterTemplate> param_def,
                            std::size_t min_size = 0,
                            std::size_t max_size = std::numeric_limits<uint16_t>::max(),
                            std::size_t step = 1);

  void silence_param_init_warnings(bool enable) { silence_param_init_warnings_ = enable; }

 private:
  void add_param_rec(const std::shared_ptr<ParamRecBase>& rec);

  bool silence_param_init_warnings_{false};
  std::map<std::string, std::shared_ptr<ParamRecBase> > param_map;
  std::map<std::string, int> supported_type_names;
};

template <typename ParamType>
void StoredQueryParamRegistry::register_scalar_param(const std::string& name,
                                                     const std::string& description,
                                                     bool required,
						     bool silent)
{
  std::shared_ptr<ScalarParameterRec> rec(new ScalarParameterRec);
  rec->name = name;
  rec->description = description;
  rec->param_def = std::make_shared<ScalarParameterTemplate>(
      *get_config(), name, silence_param_init_warnings_ or silent);
  rec->type_name = typeid(ParamType).name();
  rec->required = required;
  add_param_rec(rec);
}

template <typename ParamType>
void StoredQueryParamRegistry::register_array_param(const std::string& name,
                                                    const std::string& description,
                                                    std::size_t min_size,
                                                    std::size_t max_size,
                                                    std::size_t step,
						    bool silent)
{
  std::shared_ptr<ArrayParameterRec> rec(new ArrayParameterRec);
  rec->name = name;
  rec->description = description;
  rec->param_def = std::make_shared<ArrayParameterTemplate>(
      *get_config(), name, min_size, max_size, silence_param_init_warnings_ or silent);
  rec->type_name = typeid(ParamType).name();
  rec->min_size = min_size;
  rec->max_size = max_size;
  rec->step = step;
  add_param_rec(rec);
}

}  // namespace WFS
}  // namespace Plugin
}  // namespace SmartMet
