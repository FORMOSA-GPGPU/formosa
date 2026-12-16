// SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
//
// SPDX-License-Identifier: Apache-2.0

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <fnmatch.h>
#include <liblv/binding.h>
#include <liblv/log.h>
#include <liblv/statistics.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace lv::stats {
namespace detail {

const char *checked_name(const char *name) {
  if (name == nullptr || *name == '\0') {
    LV_FATAL("Statistic name must not be empty");
  }
  // A dot separates the levels of a statistics path.
  if (std::strchr(name, '.'))
    LV_FATAL("Statistics name must not contain '.': {}", name);
  return name;
}

struct SnapshotNode {
  virtual ~SnapshotNode() = default;
  virtual std::shared_ptr<SnapshotNode> clone(Copier &) const = 0;
};

// Scalar evaluation behind an Expr handle: integer/real arithmetic and formula
// text. Composite nodes retain operands through Expr handles; they never retain
// native modules or groups. Registration, metadata and reset belong to
// Statistic.
struct InvalidValue : std::domain_error {
  InvalidValue() : std::domain_error("undefined statistics value") {}
};

struct Node : SnapshotNode {
  /**
   * @brief The value in integer arithmetic; false if it is invalid: read
   * across a reset, out of range, or divided by zero.
   */
  virtual bool try_integer(Integer &out) const = 0;
  /** @brief The value in real arithmetic; NaN if it is invalid. */
  virtual Real real() const = 0;
  /** @brief The value in integer arithmetic for a caller; invalid throws. */
  Integer integer() const {
    Integer value;
    if (!try_integer(value)) throw InvalidValue();
    return value;
  }
  // An undefined expression evaluates to 0.
  static bool integer_of(const Expr &expression, Integer &out) {
    if (!expression.node_) {
      out = 0;
      return true;
    }
    return expression.node_->try_integer(out);
  }
  static Real real_of(const Expr &expression) {
    return expression.node_ ? expression.node_->real() : 0.0;
  }
  virtual std::string expr() const = 0;
  // Append direct expression dependencies for cycle detection. Leaves append
  // nothing; these borrowed pointers are only used during graph traversal.
  virtual void append_operand_nodes(std::vector<const Node *> &) const {}

  static const Node *expression_node(const Expr &expression) {
    return expression.node_.get();
  }
  // Includes this node. Rejecting such a dependency before formula assignment
  // prevents both recursive evaluation and a shared_ptr ownership cycle.
  bool depends_on(const Node *target) const {
    std::vector<const Node *> pending{this};
    std::unordered_set<const Node *> visited;
    while (!pending.empty()) {
      const auto *current = pending.back();
      pending.pop_back();
      if (current == target) return true;
      if (current && visited.insert(current).second)
        current->append_operand_nodes(pending);
    }
    return false;
  }
};

// Registered data shared by MetricBase handles and Group entries. Provides
// metadata, TOML output and reset; a statistic need not be scalar (e.g.
// ArrayData).
struct Statistic {
  Statistic(const char *name, const char *desc)
      : name(checked_name(name)), desc(desc ? desc : "") {}
  virtual ~Statistic() = default;
  virtual std::string formula() const { return {}; }
  virtual void append_values(std::vector<Real> &out) const = 0;
  virtual toml::table tabularize() const = 0;
  virtual void reset() = 0;
  std::string name;
  std::string desc;
};

struct StoredValues : Statistic {
  using Statistic::Statistic;
  virtual Integer *numbers() = 0;
  virtual size_t size() const = 0;
  uint64_t epoch = 0;
  bool valid = true;
  void reset() final {
    ++epoch;
    valid = true;
    std::fill_n(numbers(), size(), 0);
  }
};

// Rebind shared operands by identity, including references across groups.
struct Copier {
  Expr expression(Expr source) {
    if (!source.node_)
      LV_FATAL("Cannot capture an undefined statistics formula");
    source.node_ = clone(source.node_);
    return source;
  }
  template <class T>
  std::shared_ptr<T> clone(const std::shared_ptr<T> &source) {
    const auto &key = dynamic_cast<const SnapshotNode &>(*source);
    auto it = nodes.find(&key);
    if (it == nodes.end()) {
      auto result = key.clone(*this);
      it = nodes.emplace(&key, result).first;
      if (auto leaf = std::dynamic_pointer_cast<StoredValues>(source)) {
        originals.push_back(leaf);
        copies.push_back(std::dynamic_pointer_cast<StoredValues>(result));
      }
    }
    return std::dynamic_pointer_cast<T>(it->second);
  }
  std::unordered_map<const SnapshotNode *, std::shared_ptr<SnapshotNode>> nodes;
  std::vector<std::shared_ptr<StoredValues>> originals, copies;
};

// Metric's mutable integer storage. Both bases view the same object: Statistic
// exposes it to the group, while Node exposes its live value to expressions.
struct Counter : StoredValues, Node {
  using StoredValues::StoredValues;
  Integer *numbers() override { return &value; }
  size_t size() const override { return 1; }
  std::shared_ptr<SnapshotNode> clone(Copier &) const override {
    return std::make_shared<Counter>(*this);
  }
  Integer value = 0;
  bool try_integer(Integer &out) const override {
    out = value;
    return valid;
  }
  Real real() const override { return valid ? static_cast<Real>(value) : NAN; }
  void append_values(std::vector<Real> &out) const override {
    out.push_back(real());
  }
  std::string expr() const override { return name; }
  toml::table tabularize() const override {
    if (!valid) return toml::table{{"val", NAN}, {"desc", desc}};
    return toml::table{{"val", value}, {"desc", desc}};
  }
};

// Formula's stable identity. Assignment replaces value, so existing expressions
// still follow the formula. T selects dump arithmetic; consumers select theirs.
template <typename T>
struct FormulaData : Statistic, Node {
  using Statistic::Statistic;
  Expr value;
  std::shared_ptr<SnapshotNode> clone(Copier &copy) const override {
    auto result = std::make_shared<FormulaData>(*this);
    result->value = copy.expression(value);
    return result;
  }
  bool try_integer(Integer &out) const override {
    return integer_of(value, out);
  }
  Real real() const override { return real_of(value); }
  std::string expr() const override { return value.expr(); }
  // The value in the formula's own arithmetic; NaN if it is invalid.
  Real own_value() const {
    if constexpr (std::is_same_v<T, Integer>) {
      Integer v;
      return try_integer(v) ? static_cast<Real>(v) : NAN;
    } else {
      return real();
    }
  }
  void append_values(std::vector<Real> &out) const override {
    const Real v = own_value();
    out.push_back(std::isfinite(v) ? v : NAN);
  }
  std::string formula() const override { return expr(); }
  void append_operand_nodes(std::vector<const Node *> &out) const override {
    out.push_back(expression_node(value));
  }
  toml::table tabularize() const override {
    toml::table result{{"desc", desc}, {"formula", expr()}};
    if constexpr (std::is_same_v<T, Integer>) {
      Integer v;
      if (try_integer(v))
        result.insert("val", v);
      else
        result.insert("val", NAN);
    } else {
      result.insert("val", real());
    }
    return result;
  }
  void reset() override {}
};

// Array's shared counter storage. Scalar element/reduction nodes retain this
// data separately because the whole array cannot be evaluated as one number.
struct ArrayData : StoredValues, SnapshotNode {
  std::shared_ptr<SnapshotNode> clone(Copier &) const override {
    return std::make_shared<ArrayData>(*this);
  }
  ArrayData(const char *name, const char *desc, uint32_t n)
      : StoredValues(name, desc), values(n, 0) {}
  std::vector<Integer> values;
  Integer *numbers() override { return values.data(); }
  size_t size() const override { return values.size(); }
  void append_values(std::vector<Real> &out) const override {
    for (auto v : values) out.push_back(valid ? static_cast<Real>(v) : NAN);
  }
  // Out-of-range writes are no-ops, whether made through Array or Element.
  void incr(uint32_t index, Integer value) {
    if (index < values.size()) values[index] += value;
  }
  void decr(uint32_t index, Integer value) {
    if (index < values.size()) values[index] -= value;
  }
  void set(uint32_t index, Integer value) {
    if (index < values.size()) values[index] = value;
  }
  toml::table tabularize() const override {
    toml::array array;
    for (auto value : values) {
      if (valid)
        array.push_back(value);
      else
        array.push_back(NAN);
    }
    return toml::table{{"val", array}, {"desc", desc}};
  }
};

struct ArrayElement : Node {
  ArrayElement(std::shared_ptr<ArrayData> array, uint32_t index)
      : array(std::move(array)), index(index) {}
  std::shared_ptr<ArrayData> array;
  uint32_t index;
  std::shared_ptr<SnapshotNode> clone(Copier &copy) const override {
    if (index >= array->values.size())
      LV_FATAL("Invalid array element {}[{}]", array->name, index);
    return std::make_shared<ArrayElement>(copy.clone(array), index);
  }
  bool try_integer(Integer &out) const override {
    out = array->values[index];
    return array->valid;
  }
  Real real() const override {
    return array->valid ? static_cast<Real>(array->values[index]) : NAN;
  }
  std::string expr() const override {
    return fmt::format("{}[{}]", array->name, index);
  }
};

struct Sum : Node {
  explicit Sum(std::shared_ptr<ArrayData> array) : array(std::move(array)) {}
  std::shared_ptr<ArrayData> array;
  std::shared_ptr<SnapshotNode> clone(Copier &copy) const override {
    return std::make_shared<Sum>(copy.clone(array));
  }
  bool try_integer(Integer &out) const override {
    if (!array->valid) return false;
    out = 0;
    for (auto v : array->values)
      if (__builtin_add_overflow(out, v, &out)) return false;
    return true;
  }
  Real real() const override {
    Integer total;
    return try_integer(total) ? static_cast<Real>(total) : NAN;
  }
  std::string expr() const override {
    return fmt::format("sum({})", array->name);
  }
};

struct Average : Sum {
  using Sum::Sum;
  std::shared_ptr<SnapshotNode> clone(Copier &copy) const override {
    return std::make_shared<Average>(copy.clone(array));
  }
  bool try_integer(Integer &out) const override {
    Integer total;
    if (array->values.empty() || !Sum::try_integer(total)) return false;
    out = total / static_cast<Integer>(array->values.size());
    return true;
  }
  Real real() const override {
    if (!array->valid) return NAN;
    return std::accumulate(array->values.begin(), array->values.end(), 0.0) /
           array->values.size();
  }
  std::string expr() const override {
    return fmt::format("avg({})", array->name);
  }
};

template <typename T>
struct Constant : Node {
  std::shared_ptr<SnapshotNode> clone(Copier &) const override {
    return std::make_shared<Constant>(*this);
  }
  explicit Constant(T value) : value(value) {}
  T value;
  bool try_integer(Integer &out) const override {
    if constexpr (std::is_same_v<T, Real>) {
      constexpr Real min = std::numeric_limits<Integer>::min();
      if (!(value >= min && value < -min)) return false;
    }
    out = static_cast<Integer>(value);
    return true;
  }
  Real real() const override { return static_cast<Real>(value); }
  std::string expr() const override { return fmt::format("{}", value); }
};

struct Negate : Node {
  explicit Negate(Expr value) : value(std::move(value)) {}
  Expr value;
  std::shared_ptr<SnapshotNode> clone(Copier &copy) const override {
    return std::make_shared<Negate>(copy.expression(value));
  }
  bool try_integer(Integer &out) const override {
    Integer v;
    if (!integer_of(value, v) || v == std::numeric_limits<Integer>::min())
      return false;
    out = -v;
    return true;
  }
  Real real() const override { return -real_of(value); }
  std::string expr() const override { return fmt::format("-{}", value.expr()); }
  void append_operand_nodes(std::vector<const Node *> &out) const override {
    out.push_back(expression_node(value));
  }
};

template <char Op>
struct Binary : Node {
  Binary(Expr lhs, Expr rhs) : lhs(std::move(lhs)), rhs(std::move(rhs)) {}
  Expr lhs, rhs;
  bool snapshot = false;
  std::shared_ptr<SnapshotNode> clone(Copier &copy) const override {
    auto left = copy.expression(lhs);
    auto result =
        std::make_shared<Binary>(std::move(left), copy.expression(rhs));
    result->snapshot = true;
    return result;
  }
  bool try_integer(Integer &out) const override {
    Integer a, b;
    if (!integer_of(lhs, a) || !integer_of(rhs, b)) return false;
    if constexpr (Op == '+') return !__builtin_add_overflow(a, b, &out);
    if constexpr (Op == '-') return !__builtin_sub_overflow(a, b, &out);
    if constexpr (Op == '*') return !__builtin_mul_overflow(a, b, &out);
    if constexpr (Op == '/' || Op == '%') {
      if (!b || (a == std::numeric_limits<Integer>::min() && b == -1))
        return false;
      out = Op == '/' ? a / b : a % b;
      return true;
    }
  }
  Real real() const override {
    if constexpr (Op == '%') {
      Integer v;
      return try_integer(v) ? static_cast<Real>(v) : NAN;
    } else {
      const Real a = real_of(lhs), b = real_of(rhs);
      if constexpr (Op == '+') return a + b;
      if constexpr (Op == '-') return a - b;
      if constexpr (Op == '*') return a * b;
      if constexpr (Op == '/') {
        if (snapshot && b == 0) return std::numeric_limits<Real>::quiet_NaN();
        return a / b;
      }
    }
  }
  std::string expr() const override {
    return fmt::format("({} {} {})", lhs.expr(), Op, rhs.expr());
  }
  void append_operand_nodes(std::vector<const Node *> &out) const override {
    out.push_back(expression_node(lhs));
    out.push_back(expression_node(rhs));
  }
};

Expr make_const(Integer value) {
  return Expr(std::make_shared<Constant<Integer>>(value));
}
Expr make_const(Real value) {
  return Expr(std::make_shared<Constant<Real>>(value));
}
Expr add(const Expr &lhs, const Expr &rhs) {
  return Expr(std::make_shared<Binary<'+'>>(lhs, rhs));
}
Expr sub(const Expr &lhs, const Expr &rhs) {
  return Expr(std::make_shared<Binary<'-'>>(lhs, rhs));
}
Expr mul(const Expr &lhs, const Expr &rhs) {
  return Expr(std::make_shared<Binary<'*'>>(lhs, rhs));
}
Expr div(const Expr &lhs, const Expr &rhs) {
  return Expr(std::make_shared<Binary<'/'>>(lhs, rhs));
}
Expr mod(const Expr &lhs, const Expr &rhs) {
  return Expr(std::make_shared<Binary<'%'>>(lhs, rhs));
}

// LuaJIT numbers are doubles; preserve fractions until the consumer evaluates.
auto binary_binding(Expr (*operation)(const Expr &, const Expr &)) {
  return sol::overload(
      operation,
      [operation](const Expr &lhs, Real rhs) {
        return operation(lhs, make_const(rhs));
      },
      [operation](Real lhs, const Expr &rhs) {
        return operation(make_const(lhs), rhs);
      });
}
}  // namespace detail

Expr::Expr(std::shared_ptr<detail::Node> node) : node_(std::move(node)) {}
Expr::operator Integer() const { return node_ ? node_->integer() : 0; }
Expr::operator Real() const { return node_ ? node_->real() : 0.0; }
std::string Expr::expr() const {
  if (!node_) return "undefined";
  if (scope_)
    return *scope_ + "." + dynamic_cast<const detail::Statistic &>(*node_).name;
  return node_->expr();
}
Expr operator-(const Expr &value) {
  return Expr(std::make_shared<detail::Negate>(value));
}

MetricBase::MetricBase(std::shared_ptr<detail::Statistic> data)
    : data_(std::move(data)) {}
toml::table MetricBase::tabularize() const { return data_->tabularize(); }
void MetricBase::reset() { data_->reset(); }
const std::string &MetricBase::name() const { return data_->name; }
const std::string &MetricBase::desc() const { return data_->desc; }

Metric::Metric(Group *parent, const char *name, const char *desc)
    : MetricBase(std::make_shared<detail::Counter>(name, desc)) {
  parent->add_child(this);
}
Metric::operator Expr() const {
  return Expr(std::static_pointer_cast<detail::Counter>(data_));
}
Metric::operator Integer() const {
  return static_cast<detail::Counter *>(data_.get())->value;
}
void Metric::incr(Integer value) {
  static_cast<detail::Counter *>(data_.get())->value += value;
}
void Metric::decr(Integer value) {
  static_cast<detail::Counter *>(data_.get())->value -= value;
}
void Metric::set(Integer value) {
  static_cast<detail::Counter *>(data_.get())->value = value;
}

Array::Array(Group *parent, const char *name, const char *desc, uint32_t n)
    : MetricBase(std::make_shared<detail::ArrayData>(name, desc, n)),
      sum_(std::make_shared<detail::Sum>(
          std::static_pointer_cast<detail::ArrayData>(data_))),
      avg_(std::make_shared<detail::Average>(
          std::static_pointer_cast<detail::ArrayData>(data_))) {
  elements_.reserve(n);
  for (uint32_t i = 0; i < n; ++i) elements_.emplace_back(this, i);
  parent->add_child(this);
}
Array::Element::Element(Array *parent, uint32_t index)
    : element_(std::make_shared<detail::ArrayElement>(
          std::static_pointer_cast<detail::ArrayData>(parent->data_), index)) {}
Array::Element::operator Expr() const { return Expr(element_); }
Array::Element::operator Integer() const { return element_->integer(); }
void Array::Element::incr(Integer value) {
  element_->array->incr(element_->index, value);
}
void Array::Element::decr(Integer value) {
  element_->array->decr(element_->index, value);
}
void Array::Element::set(Integer value) {
  element_->array->set(element_->index, value);
}
void Array::incr(uint32_t i, Integer value) {
  static_cast<detail::ArrayData *>(data_.get())->incr(i, value);
}
void Array::decr(uint32_t i, Integer value) {
  static_cast<detail::ArrayData *>(data_.get())->decr(i, value);
}
void Array::set(uint32_t i, Integer value) {
  static_cast<detail::ArrayData *>(data_.get())->set(i, value);
}
void Array::reset(uint32_t i) {
  auto &array = static_cast<detail::ArrayData &>(*data_);
  if (i < array.values.size()) {
    ++array.epoch;
    array.set(i, 0);
  }
}

template <typename T>
Formula<T>::Formula(Group *parent, const char *name, const char *desc)
    : MetricBase(std::make_shared<detail::FormulaData<T>>(name, desc)) {
  parent->add_child(this);
}
template <typename T>
Formula<T>::operator Expr() const {
  return Expr(std::static_pointer_cast<detail::FormulaData<T>>(data_));
}
template <typename T>
Formula<T>::operator Integer() const {
  return static_cast<detail::FormulaData<T> *>(data_.get())->integer();
}
template <typename T>
Formula<T>::operator Real() const {
  return static_cast<detail::FormulaData<T> *>(data_.get())->real();
}
template <typename T>
Formula<T> &Formula<T>::operator=(const Expr &expression) {
  auto *formula = static_cast<detail::FormulaData<T> *>(data_.get());
  if (expression.node_ && expression.node_->depends_on(formula)) {
    LV_FATAL("Cyclic statistic formula: {}", name());
  }
  formula->value = expression;
  return *this;
}
template class Formula<Integer>;
template class Formula<Real>;

// Private shared implementation of Group. Copies of the public handle refer to
// this same registration hierarchy; mutations are visible through every copy.
struct Group::Data {
  using Statistics = std::vector<std::shared_ptr<detail::Statistic>>;
  explicit Data(const char *name)
      : name(detail::checked_name(name)),
        label(std::make_shared<const std::string>(this->name)) {}
  // Group::name() refers to name, which a rename updates in place. The
  // expressions that get() returns share label, the name at their lookup.
  std::string name;
  std::shared_ptr<const std::string> label;
  Statistics children;
  // Registration keys belong to the parent; a child's display name may change.
  std::vector<std::pair<std::string, Group>> groups;
  Statistics outputs;
  std::vector<std::shared_ptr<detail::StoredValues>> leaves;
  // The root of the snapshot that holds this group, if any. A snapshot is
  // read-only, and a handle into it holds its root, so the owner of a
  // snapshot that it overwrites can tell whether anyone still holds it.
  std::weak_ptr<Data> snapshot;
  bool in_snapshot() const { return !snapshot.expired(); }
  template <typename T>
  std::shared_ptr<T> hold(const std::shared_ptr<T> &part) const {
    if (auto root = snapshot.lock())
      return std::shared_ptr<T>(root, part.get());
    return part;
  }
  // All captures of one selection share this metadata and leaf order.
  std::shared_ptr<const std::vector<Selection::Output>> metadata;

  // Preserve original paths even for dependencies used across groups.
  Group hierarchy(const detail::Copier &copy) const {
    Group result(name.c_str());
    for (const auto &child : children) {
      auto it = copy.nodes.find(
          dynamic_cast<const detail::SnapshotNode *>(child.get()));
      if (it != copy.nodes.end())
        result.data_->children.push_back(
            std::dynamic_pointer_cast<detail::Statistic>(it->second));
    }
    for (const auto &[key, group] : groups) {
      auto sub = group.data_->hierarchy(copy);
      if (!sub.data_->children.empty() || !sub.data_->groups.empty())
        result.data_->groups.emplace_back(key, std::move(sub));
    }
    return result;
  }

  static void mark_snapshot(Data &group, const std::shared_ptr<Data> &root) {
    group.snapshot = root;
    for (auto &entry : group.groups) mark_snapshot(*entry.second.data_, root);
  }

  Group duplicate(Statistics selected, detail::Copier &copy) const {
    for (auto &out : selected) out = copy.clone(out);
    auto result = hierarchy(copy);
    mark_snapshot(*result.data_, result.data_);
    result.data_->outputs = std::move(selected);
    result.data_->leaves = std::move(copy.copies);
    result.data_->metadata = metadata;
    return result;
  }
  Group duplicate() const {
    detail::Copier copy;
    return duplicate(outputs, copy);
  }
};

namespace {
using Path = std::vector<std::string>;

bool MatchSegments(const Path &pattern, const Path &path, size_t p = 0,
                   size_t n = 0) {
  if (p == pattern.size()) return n == path.size();
  if (pattern[p] == "**") {
    for (; n <= path.size(); ++n)
      if (MatchSegments(pattern, path, p + 1, n)) return true;
    return false;
  }
  return n < path.size() &&
         fnmatch(pattern[p].c_str(), path[n].c_str(), 0) == 0 &&
         MatchSegments(pattern, path, p + 1, n + 1);
}

std::vector<Path> SplitPatterns(const Path &patterns) {
  std::vector<Path> parts;
  for (const auto &pattern : patterns) {
    std::istringstream stream(pattern);
    auto &segments = parts.emplace_back();
    for (std::string segment; std::getline(stream, segment, '.');)
      segments.push_back(segment);
    if (pattern.empty() || pattern.back() == '.' ||
        std::find(segments.begin(), segments.end(), "") != segments.end())
      LV_FATAL("Invalid statistics path pattern '{}'", pattern);
  }
  return parts;
}
}  // namespace

Selection Group::select(const Path &patterns) const {
  return select(patterns, {});
}

Selection Group::select(const Path &patterns, const Path &exclude) const {
  detail::Copier copy;
  auto metadata = std::make_shared<std::vector<Selection::Output>>();
  Data::Statistics outputs;
  std::vector<bool> matched(patterns.size());
  const auto parts = SplitPatterns(patterns), omitted = SplitPatterns(exclude);
  // Each selected statistic with its path and the first pattern selecting it.
  struct Found {
    size_t pattern;
    std::shared_ptr<detail::Statistic> statistic;
    Path path;
  };
  std::vector<Found> found;
  Path path;
  auto visit = [&](auto &self, const Data &group) -> void {
    for (const auto &child : group.children) {
      path.push_back(child->name);
      std::optional<size_t> first;
      for (size_t i = 0; i < parts.size(); ++i) {
        if (!MatchSegments(parts[i], path)) continue;
        matched[i] = true;
        if (!first) first = i;
      }
      for (const auto &pattern : omitted)
        if (MatchSegments(pattern, path)) first.reset();
      if (first) found.push_back({*first, child, path});
      path.pop_back();
    }
    for (const auto &[key, subgroup] : group.groups) {
      path.push_back(key);
      self(self, *subgroup.data_);
      path.pop_back();
    }
  };
  visit(visit, *data_);
  // Outputs follow the patterns, as the selection lists them.
  std::stable_sort(found.begin(), found.end(),
                   [](const Found &a, const Found &b) {
                     return a.pattern < b.pattern;
                   });
  for (auto &[pattern, child, at] : found) {
    outputs.push_back(child);
    const auto name = fmt::format("{}", fmt::join(at, "."));
    const Path groups(at.begin(), at.end() - 1);
    if (auto array = dynamic_cast<detail::ArrayData *>(child.get())) {
      for (size_t i = 0; i < array->values.size(); ++i) {
        metadata->push_back({fmt::format("{}[{}]", name, i),
                             child->desc,
                             {},
                             groups,
                             fmt::format("{}[{}]", at.back(), i)});
      }
    } else {
      metadata->push_back(
          {name, child->desc, child->formula(), groups, at.back()});
    }
  }
  for (size_t i = 0; i < patterns.size(); ++i) {
    if (matched[i]) continue;
    if (patterns[i].find_first_of("*?[") == std::string::npos)
      LV_FATAL("No statistic matches '{}'", patterns[i]);
    LV_WARNING("No statistic matches '{}'", patterns[i]);
  }
  // The prototype freezes the formulas but reads its ordered leaves from the
  // model.
  auto prototype = data_->duplicate(std::move(outputs), copy);
  prototype.data_->metadata = std::move(metadata);
  prototype.data_->leaves = std::move(copy.originals);
  // A selection of a snapshot reads its storage, so it holds the snapshot too.
  for (auto &leaf : prototype.data_->leaves) leaf = data_->hold(leaf);
  return Selection(std::move(prototype));
}

Group Selection::capture() const {
  auto result = prototype_.data_->duplicate();
  read_into(result);
  return result;
}

void Selection::read_into(Group &result) const {
  for (size_t i = 0; i < prototype_.data_->leaves.size(); ++i) {
    auto &from = *prototype_.data_->leaves[i];
    auto &to = *result.data_->leaves[i];
    std::copy_n(from.numbers(), from.size(), to.numbers());
    to.epoch = from.epoch;
    to.valid = from.valid;
  }
}

const std::vector<Selection::Output> &Selection::outputs() const {
  return *prototype_.data_->metadata;
}

Group Group::operator-(const Group &previous) const {
  if (!data_->metadata || data_->metadata != previous.data_->metadata)
    LV_FATAL("Statistics subtraction needs captures of the same selection");
  auto result = data_->duplicate();
  subtract_into(previous, result);
  return result;
}

void Group::subtract_into(const Group &previous, Group &result) const {
  for (size_t i = 0; i < data_->leaves.size(); ++i) {
    auto &now = *data_->leaves[i], &before = *previous.data_->leaves[i];
    auto &out = *result.data_->leaves[i];
    out.epoch = now.epoch;
    out.valid = now.valid && before.valid && now.epoch == before.epoch;
    const auto *src = now.numbers(), *base = before.numbers();
    auto *dest = out.numbers();
    for (size_t j = 0; j < now.size(); ++j)
      if (__builtin_sub_overflow(src[j], base[j], &dest[j])) out.valid = false;
  }
}

void Selection::values(const Group &snapshot, std::vector<Real> &out) const {
  if (prototype_.data_->metadata != snapshot.data_->metadata)
    LV_FATAL("Snapshot belongs to another statistics selection");
  out.clear();
  out.reserve(outputs().size());
  for (const auto &channel : snapshot.data_->outputs)
    channel->append_values(out);
}

Group::Group(const char *name) : data_(std::make_shared<Data>(name)) {}
const std::string &Group::name() const { return data_->name; }
void Group::set_name(const char *name) {
  if (data_->in_snapshot())
    LV_FATAL("Statistics snapshot is read-only: {}", this->name());
  data_->name = detail::checked_name(name);
  data_->label = std::make_shared<const std::string>(data_->name);
}

Group Group::sub_group(const std::string &name) const {
  for (const auto &[key, group] : data_->groups) {
    if (key != name) continue;
    auto result = group;
    result.data_ = data_->hold(group.data_);
    return result;
  }
  LV_FATAL("Statistics group not found: {}.{}", this->name(), name);
}

Expr Group::get(const std::string &name) const {
  for (const auto &child : data_->children) {
    if (child->name != name) continue;
    auto node = std::dynamic_pointer_cast<detail::Node>(child);
    if (!node) LV_FATAL("Statistic is not scalar: {}.{}", this->name(), name);
    Expr result(data_->hold(node));
    result.scope_ = data_->label;
    return result;
  }
  for (const auto &entry : data_->groups) {
    if (entry.first == name)
      LV_FATAL("Statistic is not scalar: {}.{}", this->name(), name);
  }
  LV_FATAL("Statistic not found: {}.{}", this->name(), name);
}

void Group::validate_child_name(const std::string &name) const {
  if (data_->in_snapshot())
    LV_FATAL("Statistics snapshot is read-only: {}", this->name());
  for (const auto &child : data_->children) {
    if (child->name == name)
      LV_FATAL("Duplicate statistic: {}.{}", this->name(), name);
  }
  for (const auto &entry : data_->groups) {
    if (entry.first == name)
      LV_FATAL("Duplicate statistics group: {}.{}", this->name(), name);
  }
}
void Group::add_child(MetricBase *item) {
  if (!item) LV_FATAL("Null statistic in group: {}", name());
  validate_child_name(item->name());
  data_->children.push_back(item->data_);
}
void Group::add_sub_group(Group *sub) {
  if (!sub) LV_FATAL("Null statistics group in group: {}", name());
  if (sub->data_ == data_) return;
  // A group resets and selects its whole tree, and a snapshot is read-only.
  if (sub->data_->in_snapshot())
    LV_FATAL("Statistics snapshot cannot join a group: {}", sub->name());
  validate_child_name(sub->name());
  std::vector<const Data *> pending{sub->data_.get()};
  std::unordered_set<const Data *> visited;
  while (!pending.empty()) {
    const auto *current = pending.back();
    pending.pop_back();
    if (current == data_.get()) LV_FATAL("Cyclic statistics group: {}", name());
    if (visited.insert(current).second) {
      for (const auto &entry : current->groups)
        pending.push_back(entry.second.data_.get());
    }
  }
  data_->groups.emplace_back(sub->name(), *sub);
}
toml::table Group::contents() const {
  toml::table result;
  for (const auto &entry : data_->groups)
    result.insert(entry.first, entry.second.contents());
  for (const auto &child : data_->children)
    result.insert(child->name, child->tabularize());
  return result;
}
toml::table Group::tabularize() const {
  return toml::table{{name(), contents()}};
}
std::string Group::dump_toml() const {
  std::stringstream out;
  out << toml::toml_formatter{tabularize()};
  return out.str();
}
void Group::reset() {
  if (data_->in_snapshot())
    LV_FATAL("Statistics snapshot is read-only: {}", name());
  for (const auto &child : data_->children) child->reset();
  for (auto &entry : data_->groups) entry.second.reset();
}

void RegisterBindings() {
  LV_BINDING(stats, Expr)
      .set(sol::meta_function::addition, detail::binary_binding(detail::add))
      .set(sol::meta_function::subtraction, detail::binary_binding(detail::sub))
      .set(sol::meta_function::multiplication,
           detail::binary_binding(detail::mul))
      .set(sol::meta_function::division, detail::binary_binding(detail::div))
      .set(sol::meta_function::unary_minus,
           static_cast<Expr (*)(const Expr &)>(&operator-))
      .set(sol::meta_function::to_string, &Expr::expr);

  LV_BINDING(stats, Selection)
      .method("capture", &Selection::capture,
              lv::doc("Capture an independent statistics group."));

  LV_BINDING(stats, Group)
      .method("select",
              sol::resolve<Selection(const Path &) const>(&Group::select),
              lv::params("patterns"))
      .method("select",
              sol::resolve<Selection(const Path &, const Path &) const>(
                  &Group::select),
              lv::params("patterns", "exclude"),
              lv::doc("Select paths for independent snapshots."))
      .set(sol::meta_function::subtraction, &Group::operator-)
      .constructor<const char *>(
          lv::params("name"),
          lv::doc("Create a statistics group owning its registered data."))
      .method("sub_group", &Group::sub_group, lv::params("name"),
              lv::doc("Get the group registered under this name."))
      .method("get", &Group::get, lv::params("name"),
              lv::doc("Get a read-only live scalar expression. The expression "
                      "retains its data across reset and source destruction. "
                      "Missing names and non-scalar statistics are errors."))
      .method(
          "add_real_formula", &Group::add_formula<Real>,
          lv::params("name", "desc", "expression"),
          lv::doc(
              "Register a formula whose dump uses floating-point arithmetic; "
              "return a live expression. References use their consumer's "
              "arithmetic. Expressions support +, -, *, / and unary minus."))
      .method(
          "add_integer_formula", &Group::add_formula<Integer>,
          lv::params("name", "desc", "expression"),
          lv::doc("Register a formula whose dump uses int64 arithmetic without "
                  "converting counters through Lua numbers; return a live "
                  "expression. References use their consumer's arithmetic."))
      .method("add_sub_group", &Group::add_sub_group, lv::params("sub_group"),
              lv::doc("Retain a child group's statistics data. Registration "
                      "names must be unique; cycles are rejected."))
      .method("dump_toml", &Group::dump_toml,
              lv::doc("Dump the group and children as TOML."))
      .method(
          "reset", &Group::reset,
          lv::doc("Reset child counters and arrays without changing formula "
                  "definitions."));
}

}  // namespace lv::stats
