// Intentionally small schema compiler: the supported subset is checked explicitly.
// It generates runtime validation as well as DTOs; adding unsupported schema keywords
// fails generation instead of silently weakening the wire contract.
import { readFileSync, writeFileSync, mkdirSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import './observation.mjs';
import { validatePlatforms, generateControlSwift } from './control-manifest.mjs';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const schema = JSON.parse(readFileSync(resolve(root, 'contracts/lifecycle.schema.json'), 'utf8'));
const check = process.argv.includes('--check');
const q = JSON.stringify;
const pascal = s => s[0].toUpperCase() + s.slice(1);
const identitySchema = JSON.parse(readFileSync(resolve(root, 'contracts/identity.schema.json'), 'utf8'));
const evidenceSchema = JSON.parse(readFileSync(resolve(root, 'contracts/evidence.schema.json'), 'utf8'));
const graphicsSchema = JSON.parse(readFileSync(resolve(root, 'contracts/graphics.schema.json'), 'utf8'));
const supplied = [...Object.entries(schema.$defs), ...Object.entries(identitySchema.$defs), ...Object.entries(evidenceSchema.$defs), ...Object.entries(graphicsSchema.$defs)];
if (new Set(supplied.map(([name]) => name)).size !== supplied.length) throw Error('Duplicate contract definition');
const byName = new Map(supplied), definitions = [], visited = new Set(), visiting = new Set();
const reference = rule => rule.$ref?.match(/^#\/\$defs\/(\w+)$/)?.[1];
function visit(name) {
  if (visited.has(name)) return;
  if (visiting.has(name) || !byName.has(name)) throw Error(`Cyclic/missing contract reference ${name}`);
  visiting.add(name);
  for (const rule of Object.values(byName.get(name).properties)) {
    const target = reference(rule.type === 'array' ? rule.items : rule);
    if (target) visit(target);
  }
  visiting.delete(name); visited.add(name); definitions.push([name, byName.get(name)]);
}
for (const [name] of supplied) visit(name);
const wideInteger = rule => rule.type === 'integer' && (rule.minimum < -2147483648 || rule.maximum > 2147483647);
function validateRule(rule, name) {
  if (rule.$ref) {
    if (Object.keys(rule).length !== 1 || !reference(rule) || !byName.has(reference(rule))) throw Error(`Unsupported reference ${name}`);
    return;
  }
  if (rule.type === 'array') {
    if (Object.keys(rule).some(key => !['type', 'items', 'minItems', 'maxItems'].includes(key)) ||
        !Number.isInteger(rule.minItems) || !Number.isInteger(rule.maxItems) || rule.minItems < 0 ||
        rule.maxItems < rule.minItems || rule.maxItems > 64 || !rule.items || rule.items.type === 'array')
      throw Error(`Unsupported/unbounded array ${name}`);
    validateRule(rule.items, `${name}.items`); return;
  }
  if (!['string', 'integer', 'boolean'].includes(rule.type)) throw Error(`Unsupported type ${name}`);
  for (const key of Object.keys(rule)) if (!['type', 'enum', 'minLength', 'minimum', 'maximum'].includes(key)) throw Error(`Unsupported keyword ${key}`);
  if (rule.enum && (rule.type !== 'string' || !Array.isArray(rule.enum) || rule.enum.length === 0 || rule.enum.some(value => typeof value !== 'string'))) throw Error(`Unsupported enum ${name}`);
  if ('minLength' in rule && (rule.type !== 'string' || rule.minLength !== 1)) throw Error(`Unsupported string length ${name}`);
  if (rule.type === 'integer' && (!Number.isSafeInteger(rule.minimum) || !Number.isSafeInteger(rule.maximum) || rule.minimum > rule.maximum)) throw Error(`Integer bounds must be JSON-safe integers: ${name}`);
  if (rule.type !== 'integer' && ('minimum' in rule || 'maximum' in rule)) throw Error(`Invalid numeric bounds ${name}`);
}
for (const [name, definition] of definitions) {
  if (definition.type !== 'object' || definition.additionalProperties !== true) throw Error(`Unsupported object ${name}`);
  for (const key of Object.keys(definition)) if (!['type', 'additionalProperties', 'required', 'properties'].includes(key)) throw Error(`Unsupported object keyword ${name}.${key}`);
  if (!Array.isArray(definition.required) || new Set(definition.required).size !== definition.required.length || definition.required.some(field => !(field in definition.properties))) throw Error(`Invalid required fields in ${name}`);
  for (const [field, rule] of Object.entries(definition.properties)) {
    if (rule.$ref || rule.type === 'array') { validateRule(rule, `${name}.${field}`); continue; }
    if (!['string', 'integer', 'boolean'].includes(rule.type)) throw Error(`Unsupported type ${name}.${field}`);
    for (const key of Object.keys(rule)) if (!['type', 'enum', 'minLength', 'minimum', 'maximum'].includes(key)) throw Error(`Unsupported keyword ${key}`);
    if (rule.enum && (rule.type !== 'string' || !Array.isArray(rule.enum) || rule.enum.length === 0 || rule.enum.some(value => typeof value !== 'string'))) throw Error(`Unsupported enum ${name}.${field}`);
    // Longer JSON Schema string lengths count Unicode code points, whereas the
    // native standard libraries count bytes/code units/graphemes differently.
    // Support nonempty only until a shared Unicode-length implementation exists.
    if ('minLength' in rule && (rule.type !== 'string' || rule.minLength !== 1)) throw Error(`Unsupported string length ${name}.${field}`);
    if (rule.type === 'integer' && (!Number.isSafeInteger(rule.minimum) || !Number.isSafeInteger(rule.maximum) || rule.minimum > rule.maximum)) throw Error(`Integer bounds must be JSON-safe integers: ${name}.${field}`);
    if (rule.type !== 'integer' && ('minimum' in rule || 'maximum' in rule)) throw Error(`Invalid numeric bounds ${name}.${field}`);
  }
}

const cpp = ['// Generated by contracts/generate.mjs. Do not edit.', '#pragma once', '#include "rpc/Json.h"', '#include <algorithm>', '#include <vector>', '#include <cmath>', '#include <cstdint>', '#include <optional>', '#include <string>', 'namespace corevideo::contracts {'];
const cs = ['// Generated by contracts/generate.mjs. Do not edit.', 'using System;', 'using System.Collections.Generic;', 'using System.Linq;', 'using System.Text.Json;', 'using System.Text.Json.Serialization;', 'namespace CoreVideoPro.MediaCore.Contracts;',
  'public sealed class ContractIntegerConverter : JsonConverter<int> {',
  '  public override int Read(ref Utf8JsonReader reader, Type type, JsonSerializerOptions options) {',
  '    if (reader.TokenType != JsonTokenType.Number || !reader.TryGetDouble(out var value) || !double.IsFinite(value) || Math.Truncate(value) != value || value < int.MinValue || value > int.MaxValue) throw new JsonException("Expected a 32-bit integer");',
  '    return (int)value;', '  }',
  '  public override void Write(Utf8JsonWriter writer, int value, JsonSerializerOptions options) => writer.WriteNumberValue(value);', '}'];
cs.push('public sealed class ContractSafeIntegerConverter : JsonConverter<long> {',
  '  public override long Read(ref Utf8JsonReader reader, Type type, JsonSerializerOptions options) {',
  '    if (reader.TokenType != JsonTokenType.Number || !reader.TryGetDouble(out var value) || !double.IsFinite(value) || Math.Truncate(value) != value || value < -9007199254740991d || value > 9007199254740991d) throw new JsonException("Expected an exact JSON-safe integer");',
  '    return (long)value;', '  }',
  '  public override void Write(Utf8JsonWriter writer, long value, JsonSerializerOptions options) {',
  '    if (value < -9007199254740991L || value > 9007199254740991L) throw new JsonException("Integer is outside JSON-safe bounds");',
  '    writer.WriteNumberValue(value);', '  }', '}');
const swift = ['// Generated by contracts/generate.mjs. Do not edit.', 'import Foundation'];
for (const [type, converter] of [['int', 'ContractIntegerConverter'], ['long', 'ContractSafeIntegerConverter']]) {
  cs.push(`public sealed class ${converter.replace('Converter', 'ArrayConverter')} : JsonConverter<${type}[]> {`,
    `  private static readonly ${converter} Element = new();`,
    `  public override ${type}[] Read(ref Utf8JsonReader reader, Type type, JsonSerializerOptions options) {`,
    '    if (reader.TokenType != JsonTokenType.StartArray) throw new JsonException("Expected bounded array");',
    `    var result = new List<${type}>();`,
    '    while (reader.Read()) {', '      if (reader.TokenType == JsonTokenType.EndArray) return result.ToArray();',
    '      if (result.Count == 64) throw new JsonException("Array capacity exceeded");',
    `      result.Add(Element.Read(ref reader, typeof(${type}), options));`,
    '    }', '    throw new JsonException("Incomplete array");', '  }',
    `  public override void Write(Utf8JsonWriter writer, ${type}[] value, JsonSerializerOptions options) {`,
    '    if (value.Length > 64) throw new JsonException("Array capacity exceeded");',
    '    writer.WriteStartArray(); foreach (var item in value) Element.Write(writer, item, options); writer.WriteEndArray();', '  }', '}');
}
function wireType(rule, language) {
  if (rule.$ref) return reference(rule);
  if (rule.type === 'array') {
    const item = wireType(rule.items, language);
    return language === 'cpp' ? `std::vector<${item}>` : language === 'cs' ? `${item}[]` : `[${item}]`;
  }
  if (wideInteger(rule)) return {cpp:'std::int64_t',cs:'long',swift:'Int64'}[language];
  return {cpp:{string:'std::string',integer:'int',boolean:'bool'},cs:{string:'string',integer:'int',boolean:'bool'},swift:{string:'String',integer:'Int',boolean:'Bool'}}[language][rule.type];
}
function cppCheck(rule, value) {
  const v = `(${value})`;
  if (rule.$ref) return `validate${reference(rule)}(${value})`;
  if (rule.type === 'array') return `${v}.isArray() && ${v}.asArray().size() >= ${rule.minItems} && ${v}.asArray().size() <= ${rule.maxItems} && std::all_of(${v}.asArray().begin(), ${v}.asArray().end(), [](const auto& item) { return ${cppCheck(rule.items, 'item')}; })`;
  const checks = [`${v}.${{string:'isString',integer:'isNumber',boolean:'isBool'}[rule.type]}()`];
  if (rule.type === 'integer') checks.push(`std::floor(${v}.asNumber()) == ${v}.asNumber()`, `${v}.asNumber() >= ${rule.minimum}`, `${v}.asNumber() <= ${rule.maximum}`);
  if (rule.minLength) checks.push(`!${v}.asString().empty()`);
  if (rule.enum) checks.push(`(${rule.enum.map(x => `${v}.asString() == ${q(x)}`).join(' || ')})`);
  return checks.join(' && ');
}
function csCheck(rule, value) {
  if (rule.$ref) return `${reference(rule)}Contract.Validate(${value})`;
  if (rule.type === 'array') return `${value}.ValueKind == JsonValueKind.Array && ${value}.GetArrayLength() >= ${rule.minItems} && ${value}.GetArrayLength() <= ${rule.maxItems} && ${value}.EnumerateArray().All(item => ${csCheck(rule.items, 'item')})`;
  const checks = [rule.type === 'boolean' ? `(${value}.ValueKind == JsonValueKind.True || ${value}.ValueKind == JsonValueKind.False)` : `${value}.ValueKind == JsonValueKind.${rule.type === 'string' ? 'String' : 'Number'}`];
  if (rule.type === 'integer') checks.push(`${value}.TryGetDouble(out var ${value}Number)`, `double.IsFinite(${value}Number)`, `Math.Truncate(${value}Number) == ${value}Number`, `${value}Number >= ${rule.minimum}`, `${value}Number <= ${rule.maximum}`);
  if (rule.minLength) checks.push(`${value}.GetString()!.Length >= 1`);
  if (rule.enum) checks.push(`(${rule.enum.map(x => `${value}.GetString() == ${q(x)}`).join(' || ')})`);
  return checks.join(' && ');
}
function swiftCheck(rule, value, indent, depth = 0) {
  const parsed = `parsed${depth}`;
  if (rule.$ref) {
    swift.push(`${indent}guard let ${parsed} = ${value} as? [String: Any], validate${reference(rule)}(${parsed}) else { return false }`);
  } else if (rule.type === 'array') {
    swift.push(`${indent}guard let ${parsed} = ${value} as? [Any], ${parsed}.count >= ${rule.minItems}, ${parsed}.count <= ${rule.maxItems} else { return false }`, `${indent}for item in ${parsed} {`);
    swiftCheck(rule.items, 'item', `${indent}  `, depth + 1); swift.push(`${indent}}`);
  } else if (rule.type === 'string') {
    swift.push(`${indent}guard let ${parsed} = ${value} as? String else { return false }`);
    if (rule.minLength) swift.push(`${indent}if ${parsed}.isEmpty { return false }`);
    if (rule.enum) swift.push(`${indent}if !${q(rule.enum)}.contains(${parsed}) { return false }`);
  } else {
    swift.push(`${indent}guard let ${parsed} = ${value} as? NSNumber else { return false }`,
      `${indent}if CFGetTypeID(${parsed}) ${rule.type === 'boolean' ? '!=' : '=='} CFBooleanGetTypeID() { return false }`);
    if (rule.type === 'integer') swift.push(`${indent}if ${parsed}.doubleValue.rounded() != ${parsed}.doubleValue || ${parsed}.doubleValue < ${rule.minimum} || ${parsed}.doubleValue > ${rule.maximum} { return false }`);
  }
}

for (const [name, def] of definitions) {
  const fields = Object.entries(def.properties);
  const required = field => def.required.includes(field);
  cpp.push(`struct ${name} {`);
  cs.push(`public sealed record ${name} {`);
  swift.push(`struct ${name}: Codable {`);
  for (const [field, rule] of fields) {
    const cppType = wireType(rule, 'cpp'), csType = wireType(rule, 'cs'), swiftType = wireType(rule, 'swift');
    cpp.push(`  ${required(field) ? cppType : `std::optional<${cppType}>`} ${field}{};`);
    if (!required(field)) cs.push('  [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]');
    if (rule.type === 'integer') cs.push(`  [JsonConverter(typeof(${wideInteger(rule) ? 'ContractSafeIntegerConverter' : 'ContractIntegerConverter'}))]`);
    if (rule.type === 'array' && rule.items.type === 'integer') cs.push(`  [JsonConverter(typeof(${wideInteger(rule.items) ? 'ContractSafeIntegerArrayConverter' : 'ContractIntegerArrayConverter'}))]`);
    cs.push(`  [JsonPropertyName(${q(field)})] public ${required(field) ? 'required ' : ''}${csType}${required(field) ? '' : '?'} ${pascal(field)} { get; init; }`);
    swift.push(`  var ${field}: ${swiftType}${required(field) ? '' : '?'}${required(field) ? '' : ' = nil'}`);
  }
  cpp.push('};'); cs.push('}'); swift.push('}');

  cpp.push(`inline bool validate${name}(const rpc::Json& value) {`, '  if (!value.isObject()) return false;');
  cs.push(`public static class ${name}Contract {`, '  public static bool Validate(JsonElement value) {', '    if (value.ValueKind != JsonValueKind.Object) return false;');
  swift.push(`func validate${name}(_ value: [String: Any]) -> Bool {`);
  for (const [field, rule] of fields) {

    if (rule.$ref || rule.type === 'array') {
      cpp.push(`  const auto* ${field} = value.get(${q(field)});`, `  if (${required(field) ? `!${field} || ` : `${field} && `}!(${cppCheck(rule, `*${field}`)})) return false;`);
      cs.push(`    var has${pascal(field)} = value.TryGetProperty(${q(field)}, out var ${field});`, `    if (${required(field) ? `!has${pascal(field)} || ` : `has${pascal(field)} && `}!(${csCheck(rule, field)})) return false;`);
      swift.push(`  if let raw = value[${q(field)}] {`); swiftCheck(rule, 'raw', '    ');
      swift.push(`  }${required(field) ? ' else { return false }' : ''}`); continue;
    }

    cpp.push(`  const auto* ${field} = value.get(${q(field)});`);
    const cc = [`${field}->${{string:'isString',integer:'isNumber',boolean:'isBool'}[rule.type]}()`];
    if (rule.type === 'integer') cc.push(`std::floor(${field}->asNumber()) == ${field}->asNumber()`, `${field}->asNumber() >= ${rule.minimum}`, `${field}->asNumber() <= ${rule.maximum}`);
    if (rule.minLength) cc.push(`${field}->asString().size() >= ${rule.minLength}`);
    if (rule.enum) cc.push(`(${rule.enum.map(x => `${field}->asString() == ${q(x)}`).join(' || ')})`);
    cpp.push(`  if (${required(field) ? `!${field} || ` : `${field} && `}!(${cc.join(' && ')})) return false;`);

    cs.push(`    var has${pascal(field)} = value.TryGetProperty(${q(field)}, out var ${field});`);
    const csc = [`${field}.ValueKind == JsonValueKind.${{string:'String',integer:'Number',boolean:'True'}[rule.type]}`];
    if (rule.type === 'boolean') csc[0] = `(${field}.ValueKind == JsonValueKind.True || ${field}.ValueKind == JsonValueKind.False)`;
    if (rule.type === 'integer') csc.push(`${field}.TryGetDouble(out var ${field}Number)`, `double.IsFinite(${field}Number)`, `Math.Truncate(${field}Number) == ${field}Number`, `${field}Number >= ${rule.minimum}`, `${field}Number <= ${rule.maximum}`);
    if (rule.minLength) csc.push(`${field}.GetString()!.Length >= ${rule.minLength}`);
    if (rule.enum) csc.push(`(${rule.enum.map(x => `${field}.GetString() == ${q(x)}`).join(' || ')})`);
    cs.push(`    if (${required(field) ? `!has${pascal(field)} || ` : `has${pascal(field)} && `}!(${csc.join(' && ')})) return false;`);

    swift.push(`  if let raw = value[${q(field)}] {`);
    if (rule.type === 'string') {
      swift.push('    guard let parsed = raw as? String else { return false }');
      if (rule.minLength) swift.push(`    if parsed.isEmpty { return false }`);
      if (rule.enum) swift.push(`    if !${q(rule.enum)}.contains(parsed) { return false }`);
      if (!rule.enum && !rule.minLength) swift.push('    _ = parsed');
    } else {
      swift.push('    guard let parsed = raw as? NSNumber else { return false }');
      swift.push(`    if ${rule.type === 'boolean' ? 'CFGetTypeID(parsed) != CFBooleanGetTypeID()' : 'CFGetTypeID(parsed) == CFBooleanGetTypeID()'} { return false }`);
      if (rule.type === 'integer') swift.push(`    if parsed.doubleValue.rounded() != parsed.doubleValue || parsed.doubleValue < ${rule.minimum} || parsed.doubleValue > ${rule.maximum} { return false }`);
    }
    swift.push(`  }${required(field) ? ' else { return false }' : ''}`);
  }
  cpp.push('  return true;', '}'); cs.push('    return true;', '  }', '}'); swift.push('  return true;', '}');
  cpp.push(`inline rpc::Json toJson(const ${name}& value) {`, '  rpc::Json::Object result;');
  for (const [field, rule] of fields) {
    const access = `${required(field) ? '' : '*'}value.${field}`;
    if (rule.type === 'array') {
      cpp.push(`  ${required(field) ? '' : `if (value.${field}) `}{`, '    rpc::Json::Array items;',
        `    for (const auto& item : ${access}) items.emplace_back(${rule.items.$ref ? 'toJson(item)' : wideInteger(rule.items) ? 'static_cast<double>(item)' : 'item'});`,
        `    result.emplace(${q(field)}, std::move(items));`, '  }'); continue;
    }
    if (rule.$ref) { cpp.push(`  ${required(field) ? '' : `if (value.${field}) `}result.emplace(${q(field)}, toJson(${access}));`); continue; }
    cpp.push(`  ${required(field) ? '' : `if (value.${field}) `}result.emplace(${q(field)}, ${wideInteger(rule) ? `static_cast<double>(${access})` : access});`);
  }
  cpp.push('  return result;', '}');
}
cpp.push('} // namespace corevideo::contracts');
swift.splice(2, 0, 'import CoreFoundation');
// The shared control contract (control-manifest.mjs). Validated before anything is written, so a
// stale manifest/platforms pair fails contract:generate and writes nothing.
const controlManifest = JSON.parse(readFileSync(resolve(root, 'contracts/control.manifest.json'), 'utf8'));
const controlPlatforms = JSON.parse(readFileSync(resolve(root, 'contracts/control.platforms.json'), 'utf8'));
validatePlatforms(controlManifest, controlPlatforms);
const controlSwift = generateControlSwift(controlManifest, controlPlatforms);
// The remote gateway's access rules (owner ruling 2026-12-20, reviews of #1500): ONE source each. The switcher lease is CVP's
// registry (the manifest's Switcher, ReadOnly and ExemptFields); the roles are services/remote-gateway/role-table.json. Both are
// written into src/access-rules.ts (the gateway) and public/access-rules.js (the pages), the same code with and without types.
const roleTable = JSON.parse(readFileSync(resolve(root, 'services/remote-gateway/role-table.json'), 'utf8'));
const accessLines = (ts) => {
  const A = controlManifest.Actions;
  const ids = (pick) => A.filter(pick).map((a) => a.Id).sort();
  const set = (name, doc, values) => [`/** ${doc} */`, `export const ${name}${ts ? ': ReadonlySet<string>' : ''} = new Set([`,
    ...values.map((id) => `  ${q(id)},`), ']);', ''];
  const exemptFields = {};
  for (const a of A.filter((a) => a.ExemptFields)) {
    const fields = Object.fromEntries(a.ExemptFields.map((f) => [f.Name, f.Values ?? null]));
    if (a.ExemptParam === undefined || a.ExemptParam === null) {
      // Positional: the fields are the action's own parameters.
      exemptFields[a.Id] = { index: -1, params: a.Params.map((p) => p.Name), fields };
      continue;
    }
    const index = a.Params.findIndex((p) => p.Name === a.ExemptParam);
    if (index < 0) throw Error(`ExemptFields of ${a.Id} names an unknown parameter ${a.ExemptParam}`);
    exemptFields[a.Id] = { index, params: [], fields };
  }
  const T = (typed, plain = '') => (ts ? typed : plain);
  return [
    '// GENERATED by contracts/generate.mjs from contracts/control.manifest.json (CVP\'s registry: Switcher, ReadOnly, ExemptFields)',
    '// and services/remote-gateway/role-table.json. Do not edit: change ControlActionRegistry or the role table, then run',
    '// npm run contract:generate. The gateway uses src/access-rules.ts, the pages public/access-rules.js; both are this code.',
    '',
    '/** The lease rules this code knows. CVP advertises the rules it applies in every state (leaseRules); absent (v1.5.0 and older) means 1. */',
    'export const LEASE_RULES = 2;',
    '',
    ...set('READ_ONLY_ACTIONS', 'Reads: they change nothing and only answer with data.', ids((a) => a.ReadOnly)),
    ...set('LEASE_EXEMPT_ACTIONS', 'Rules 2: actions the switcher lease never covers (Switcher false, no content allow-list). Every other action, known or not, is covered.',
      ids((a) => !a.Switcher && !a.ReadOnly && !a.ExemptFields)),
    ...set('AUDIO_ACTIONS', 'The A1 desk (not audited: faders).', ids((a) => a.Id.startsWith('audio.'))),
    ...set('LEASE_ACTIONS', 'The lease actions themselves.', ids((a) => a.Id.startsWith('control.lease.'))),
    ...set('LEGACY_EXEMPT_ACTIONS', 'Rules 1 (a CVP that does not advertise leaseRules): only reads, audio and the lease actions are outside the lease.',
      ids((a) => a.ReadOnly || a.Id.startsWith('audio.') || a.Id.startsWith('control.lease.'))),
    '/** Rules 2: actions exempt only for a call whose JSON argument carries nothing but these content fields (null: any value). It fails closed. */',
    `export const EXEMPT_FIELDS${T(': Readonly<Record<string, { index: number; params: readonly string[]; fields: Readonly<Record<string, readonly string[] | null>> }>>')} = ${JSON.stringify(exemptFields, null, 2)};`,
    '',
    `export const ROLE_ALLOW${T(': Readonly<Record<string, readonly string[]>>')} = ${JSON.stringify(roleTable.allow, null, 2)};`,
    `export const ROLE_DENY${T(': Readonly<Record<string, readonly string[]>>')} = ${JSON.stringify(roleTable.deny, null, 2)};`,
    `/** Roles that may invoke only the rules-2 allow-list (calls outside the switcher lease), whatever rules CVP advertises. */`,
    `export const ROLE_LEASE_EXEMPT_ONLY${T(': readonly string[]')} = ${JSON.stringify(roleTable.leaseExemptOnly)};`,
    '',
    '/** The JSON object an argument carries (an object, or its JSON text), or null when it is not one. */',
    `function argObject(args${T(': unknown')}, index${T(': number')})${T(': Record<string, unknown> | null')} {`,
    '  const list = Array.isArray(args) ? args : [args];',
    `  let value${T(': unknown')} = list[index];`,
    '  if (typeof value === "string") {',
    '    try { value = JSON.parse(value); } catch { return null; }',
    '  }',
    `  return value !== null && typeof value === "object" && !Array.isArray(value) ? (value${T(' as Record<string, unknown>')}) : null;`,
    '}',
    '',
    '/**',
    ' * True when another client holding the switcher lease makes this call fail with lease-held (CVP ControlLease.IsSwitcherAction).',
    ' * `args` is the wire array (or the one object a page sends); undefined judges the action alone (a content allow-list then covers it). `rules` is what CVP advertises; 1 when it does not.',
    ' */',
    `export function isLeaseCovered(action${T(': string')}, args${T('?: unknown')}, rules${T(': number')} = 1)${T(': boolean')} {`,
    '  if (rules < 2) return !LEGACY_EXEMPT_ACTIONS.has(action);',
    '  if (READ_ONLY_ACTIONS.has(action)) return false;',
    '  const exempt = Object.hasOwn(EXEMPT_FIELDS, action) ? EXEMPT_FIELDS[action] : undefined; // never a prototype key',
    '  if (!exempt) return !LEASE_EXEMPT_ACTIONS.has(action);',
    '  // An allow-list fails closed: no arguments, unreadable ones, any other field or another value covers the call.',
    '  if (args === undefined) return true;',
    '  const list = Array.isArray(args) ? args : [args];',
    `  let named${T(': Record<string, unknown> | null')} = null;`,
    '  if (exempt.index >= 0) named = argObject(list, exempt.index);',
    '  else if (list.length === 1 && exempt.params.length > 1 && list[0] !== null && typeof list[0] === "object") return true; // CVP binds positionally: a named object never runs',
    '  else {',
    '    if (list.length > exempt.params.length) return true; // more than the action takes',
    '    named = Object.fromEntries(exempt.params.map((name, i) => [name, list[i]]).filter(([, value]) => value !== undefined && value !== null));',
    '  }',
    '  if (!named) return true;',
    '  for (const [name, value] of Object.entries(named)) {',
    '    if (!Object.hasOwn(exempt.fields, name)) return true;',
    '    const values = exempt.fields[name];',
    '    if (values && !(typeof value === "string" && values.includes(value))) return true;',
    '  }',
    '  return false;',
    '}',
    '',
    `function matches(rule${T(': string')}, action${T(': string')})${T(': boolean')} {`,
    '  if (rule.endsWith(".*")) {',
    '    const prefix = rule.slice(0, -1); // keep the trailing dot',
    '    return action.startsWith(prefix) && action.length > prefix.length;',
    '  }',
    '  return action === rule;',
    '}',
    '',
    '/** The role table, plus: a lease-exempt-only role (gfx) reaches only the rules-2 allow-list (lower thirds, Q&A, scoreboard, clocks). That limit is the same whatever rules CVP advertises (an older CVP applies its own, stricter lease on top), so it takes no rules. */',
    `export function roleAllows(role${T(': string')}, action${T(': string')}, args${T('?: unknown')})${T(': boolean')} {`,
    '  if (!Object.hasOwn(ROLE_ALLOW, role)) return false;',
    '  if ((Object.hasOwn(ROLE_DENY, role) ? ROLE_DENY[role] : []).some((r) => matches(r, action))) return false;',
    '  if (ROLE_LEASE_EXEMPT_ONLY.includes(role) && isLeaseCovered(action, args, LEASE_RULES)) return false;',
    '  return ROLE_ALLOW[role].some((r) => matches(r, action));',
    '}',
  ];
};

// docs/reference/remote-control-api.md "Switcher lease": the full per-action table, generated from the manifest.
const leaseTable = () => {
  const rows = controlManifest.Actions.map((a) => {
    const lease = a.ReadOnly ? 'read (never covered)' : a.Switcher ? 'covered'
      : a.ExemptFields ? (a.ExemptParam ? 'exempt only for a call carrying nothing but ' : 'exempt with values only: ') + a.ExemptFields.map((f) => `\`${f.Name}\`` + (f.Values ? ` = ${f.Values.map((v) => `\`${v}\``).join(' or ')}` : '')).join(', ') + (a.ExemptParam ? '; otherwise covered' : '; any other value or argument is covered')
      : 'exempt';
    return `| \`${a.Id}\` | ${lease} |`;
  });
  return ['| Action | Switcher lease |', '|---|---|', ...rows];
};
const docPath = resolve(root, 'docs/reference/remote-control-api.md');
const docText = readFileSync(docPath, 'utf8').replaceAll('\r\n', '\n');
const BEGIN = '<!-- lease-table:begin (generated by contracts/generate.mjs from contracts/control.manifest.json; do not edit) -->';
const END = '<!-- lease-table:end -->';
if (!docText.includes(BEGIN) || !docText.includes(END)) throw Error('remote-control-api.md has no lease-table markers');
const docLines = (docText.slice(0, docText.indexOf(BEGIN)) + BEGIN + '\n' + leaseTable().join('\n') + '\n' + docText.slice(docText.indexOf(END))).replace(/\n$/, '').split('\n');
// The roles that may hold the switcher (role-table.json: allowed control.lease.*), for CVP's needs-switcher rule.
const switcherRoles = Object.entries(roleTable.allow).filter(([, rules]) => rules.includes('control.lease.*')).map(([role]) => role).sort();
const switcherRolesCs = [
  '// GENERATED by contracts/generate.mjs from services/remote-gateway/role-table.json (roles allowed control.lease.*). Do not edit.',
  'namespace CoreVideoPro.Control;',
  '',
  '/// <summary>The gateway roles that may hold the switcher lease (<see cref="ControlLease.SwitcherRoles"/>).</summary>',
  'public static class ControlSwitcherRoles',
  '{',
  `    public static readonly string[] Roles = [${switcherRoles.map((r) => q(r)).join(', ')}];`,
  '}',
];
let stale = false;
for (const [path, lines] of [
  ['native-shell/CoreVideoPro.Control/ControlSwitcherRoles.g.cs', switcherRolesCs],
  ['services/remote-gateway/src/access-rules.ts', accessLines(true)],
  ['services/remote-gateway/public/access-rules.js', accessLines(false)],
  ['docs/reference/remote-control-api.md', docLines],
  ['native/src/contracts/Lifecycle.h', cpp],
  ['native-shell/CoreVideoPro.MediaCore/Contracts/Lifecycle.cs', cs],
  ['mac-shell/Sources/CoreVideoProShell/Lifecycle.generated.swift', swift],
  ['mac-shell/Sources/CoreVideoProShell/ControlManifest.generated.swift', controlSwift]
]) {
  const target = resolve(root, path);
  const content = lines.join('\n') + '\n';
  if (check) {
    let existing = ''; try { existing = readFileSync(target, 'utf8'); } catch {}
    if (existing.replaceAll('\r\n', '\n') !== content) { console.error(`Stale generated contract: ${path}`); stale = true; }
  } else { mkdirSync(dirname(target), {recursive:true}); writeFileSync(target, content); }
}
if (stale) process.exitCode = 1;
