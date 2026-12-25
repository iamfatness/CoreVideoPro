// Licence build policy guard (platform phase 2, Task 9; docs/reference/cvp-licence.md "Build policy").
// Only scripts/launch-native.ps1 (npm run app) may build the dev build that skips the licence; the csproj may name the property only in
// its conditions; every packaging path must prove its exe enforces the licence and that the platform's keys are bundled.
//
// This scan is a tripwire, not the gate. The property can also arrive from places no file scan sees (an environment variable named
// like it, a command line typed by hand). The real gate is the packaging probe: scripts/verify-release-licence.ps1 runs the exe it is
// about to ship with --verify-licence-policy and stops unless that exe itself reports what native-shell/LicenceGate.props asks for
// ("dormant" with the release launch gate off, "enforced" with it on; #1573).
import assert from 'node:assert/strict';
import { readdirSync, readFileSync, statSync } from 'node:fs';
import { dirname, join, relative, sep } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';

import { unbundledKeys } from '../check-platform-jwks.mjs';

const repoRoot = join(dirname(fileURLToPath(import.meta.url)), '..', '..');
const property = 'CoreVideoDevBuild'; // the MSBuild property; this file is skipped by the scan below
const self = 'scripts/tests/licence-build-flag.test.mjs';
const launchNative = 'scripts/launch-native.ps1';
const csproj = 'native-shell/CoreVideoPro.WinUI/CoreVideoPro.WinUI.csproj';
const helper = 'scripts/verify-release-licence.ps1';
const skipDirs = new Set(['bin', 'obj', 'node_modules', '.vs', 'TestResults', 'artifacts']);

function* walk(dir) {
  for (const name of readdirSync(dir)) {
    const full = join(dir, name);
    const stat = statSync(full);
    if (stat.isDirectory()) {
      if (!skipDirs.has(name)) yield* walk(full);
    } else if (stat.size < 4 * 1024 * 1024) {
      yield full;
    }
  }
}

const rel = (full) => relative(repoRoot, full).split(sep).join('/');
const read = (path) => readFileSync(join(repoRoot, path), 'utf8');

test('the dev build property appears only in launch-native.ps1 and the csproj conditions', () => {
  const offenders = [];
  // MSBuild also reads repo-root Directory.Build.props/.targets/.rsp and *.rsp response files on every build.
  const rootFiles = readdirSync(repoRoot)
    .filter((name) => /^Directory\.Build\./i.test(name) || /\.rsp$/i.test(name))
    .map((name) => join(repoRoot, name))
    .filter((full) => statSync(full).isFile());
  for (const full of rootFiles) {
    if (readFileSync(full, 'utf8').includes(property)) offenders.push(rel(full));
  }
  for (const root of ['scripts', '.github/workflows', 'native-shell']) {
    for (const full of walk(join(repoRoot, root))) {
      const path = rel(full);
      if (path === self) continue;
      const text = readFileSync(full, 'utf8');
      if (text.includes('\0') || !text.includes(property)) continue;
      if (path === launchNative) continue;
      if (path === csproj) {
        for (const line of text.split(/\r?\n/).filter((l) => l.includes(property))) {
          if (!new RegExp(`Condition="'\\$\\(${property}\\)' (==|!=) 'true'"`).test(line)) offenders.push(`${path}: ${line.trim()}`);
        }
        continue;
      }
      offenders.push(path);
    }
  }
  assert.deepEqual(offenders, []);
});

test('npm run app builds the dev build, and only on its one publish line', () => {
  const text = read(launchNative);
  const lines = text.split(/\r?\n/).filter((l) => l.includes(property));
  assert.equal(lines.length, 1);
  assert.match(lines[0], new RegExp(`^dotnet publish .* -p:${property}=true\\s*$`));
  // npm run app reaches it through scripts/app.ps1.
  assert.match(read('scripts/app.ps1'), /launch-native\.ps1/);
  const csprojText = read(csproj);
  assert.match(csprojText, new RegExp(`Condition="'\\$\\(${property}\\)' == 'true'">\\s*<DefineConstants>\\$\\(DefineConstants\\);COREVIDEO_DEV_BUILD</DefineConstants>`));
  assert.match(csprojText, /<_Parameter1>CoreVideoLicence<\/_Parameter1>\s*<_Parameter2>dev<\/_Parameter2>/);
  assert.match(csprojText, /<_Parameter1>CoreVideoLicence<\/_Parameter1>\s*<_Parameter2>enforced<\/_Parameter2>/);
});

test('every packaging path runs the licence policy probe and the platform JWKS check', () => {
  const helperText = read(helper);
  assert.match(helperText, /'--verify-licence-policy'/);
  assert.match(helperText, /\$policy\.enforcement -ne \$expected/);
  assert.match(helperText, /LicenceGate\.props/);
  assert.match(helperText, /check-platform-jwks\.mjs/);
  assert.match(helperText, /\$LASTEXITCODE -ne 0/);

  const nativeText = read('scripts/package-native.ps1');
  const nativeProbe = nativeText.indexOf('verify-release-licence.ps1');
  assert.ok(nativeProbe > nativeText.indexOf('dotnet publish'), 'package-native.ps1 probes after it publishes');
  assert.ok(nativeProbe < nativeText.indexOf('Copy-Item -Path (Join-Path $publishDir'), 'package-native.ps1 probes before it stages');

  const alphaText = read('scripts/package-alpha.ps1');
  const alphaProbe = alphaText.indexOf("verify-release-licence.ps1') -Exe (Join-Path $publish 'CoreVideoPro.WinUI.exe')");
  assert.ok(alphaProbe > 0, 'package-alpha.ps1 probes the publish it ships');
  assert.ok(alphaProbe < alphaText.indexOf('Copy-Item -LiteralPath $_.FullName -Destination $app'), 'package-alpha.ps1 probes before it copies');

  const msixText = read('scripts/package-native-msix.ps1');
  const msixPublish = msixText.indexOf('dotnet @publishArgs');
  const msixProbe = msixText.indexOf('Assert-PackageReleaseLicence -Package $builtMsix.FullName', msixPublish);
  assert.ok(msixText.includes('verify-release-licence.ps1'), 'package-native-msix.ps1 runs the release licence gate');
  assert.ok(msixProbe > msixPublish, 'package-native-msix.ps1 probes the built package after it publishes');
  assert.ok(msixProbe < msixText.indexOf('Copy-Item -Path $builtMsix.FullName -Destination $outMsix'), 'package-native-msix.ps1 probes the package before it ships it');
  assert.ok(
    msixText.lastIndexOf('Assert-ReleaseLicence -Exe') > msixText.lastIndexOf('$resultKind = Publish-MsixLayoutFallback'),
    'package-native-msix.ps1 probes the layout fallback too',
  );

  const betaText = read('.github/workflows/beta-candidate.yml');
  const betaProbe = betaText.indexOf('scripts/verify-release-licence.ps1 -Exe artifacts/beta-publish/CoreVideoPro.WinUI.exe');
  assert.ok(betaProbe > betaText.indexOf('dotnet publish native-shell/CoreVideoPro.WinUI'), 'beta-candidate.yml probes after it publishes');
  assert.ok(betaProbe < betaText.indexOf('scripts/package-alpha.ps1'), 'beta-candidate.yml probes before it packages');
});

test('the release launch gate is one setting in LicenceGate.props, on or off, and the csproj stamps each policy', () => {
  // #1573 (owner 2026-12-24): v1.6.0 ships with the gate off (licensing dormant); the release that passes the clean-machine
  // acceptance turns it on by changing this one value.
  const props = read('native-shell/LicenceGate.props');
  const values = [...props.matchAll(/<CoreVideoLicenceGate>([^<]*)<\/CoreVideoLicenceGate>/g)].map((m) => m[1]);
  assert.equal(values.length, 1);
  assert.ok(['on', 'off'].includes(values[0]), `LicenceGate.props value is '${values[0]}'`);
  const csprojText = read(csproj);
  assert.ok(csprojText.includes('<Import Project="..\\LicenceGate.props" />'), 'the csproj imports LicenceGate.props');
  assert.match(csprojText, /COREVIDEO_LICENCE_DORMANT/);
  assert.match(csprojText, /<_Parameter1>CoreVideoLicence<\/_Parameter1>\s*<_Parameter2>dormant<\/_Parameter2>/);
  assert.match(csprojText, /CoreVideoLicenceGate is neither on nor off/);
  // The gate value is set in exactly one file.
  const setters = [];
  for (const root of ['scripts', '.github/workflows', 'native-shell']) {
    for (const full of walk(join(repoRoot, root))) {
      const path = rel(full);
      if (path === self || path === 'native-shell/LicenceGate.props') continue;
      const text = readFileSync(full, 'utf8');
      if (!text.includes('\0') && /<CoreVideoLicenceGate>|CoreVideoLicenceGate=/.test(text)) setters.push(path);
    }
  }
  assert.deepEqual(setters, []);
});

test('check-platform-jwks names every live key that is not bundled with the same point', () => {
  const key = (kid, x = 'x1', y = 'y1') => ({ kty: 'EC', crv: 'P-256', kid, x, y });
  const bundled = { keys: [key('2026-12-e8d7')] };
  assert.deepEqual(unbundledKeys({ keys: [key('2026-12-e8d7')] }, bundled), []);
  assert.deepEqual(unbundledKeys({ keys: [key('2026-12-e8d7'), key('2027-03-aaaa')] }, bundled), ['2027-03-aaaa']);
  assert.deepEqual(unbundledKeys({ keys: [key('2026-12-e8d7', 'x2')] }, bundled), ['2026-12-e8d7']);
  assert.throws(() => unbundledKeys({}, bundled), /live JWKS has no keys array/);
  // The bundled file in this tree parses and holds at least one key.
  const shipped = JSON.parse(read('native-shell/CoreVideoPro.Licensing/platform-jwks.json'));
  assert.deepEqual(unbundledKeys(shipped, shipped), []);
  assert.ok(shipped.keys.length >= 1);
});
