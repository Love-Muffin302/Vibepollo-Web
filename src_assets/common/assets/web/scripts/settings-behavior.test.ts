import assert from 'node:assert/strict';
import test from 'node:test';
import { hostReadiness, linuxCaptureState } from '../utils/hostReadiness.ts';
import {
  acknowledgeSettings,
  configBoolean,
  linuxVirtualCaptureWarning,
  settingError,
} from '../utils/settings.ts';
import { settingsFields } from '../configs/settingsSchema.ts';
import {
  NETWORK_PORT_MAX,
  NETWORK_PORT_MIN,
  networkPortError,
  networkPortRows,
  parseNetworkPort,
} from '../utils/network.ts';

test('keyboard and mouse input defaults to Auto with explicit backend overrides', async () => {
  const { settingsDefaults } = await import('../configs/settingsSchema.ts');
  const backend = settingsFields.get('keyboard_mouse_backend');
  assert.ok(backend);
  assert.equal(settingsDefaults.keyboard_mouse_backend, 'auto');
  assert.deepEqual(backend.options?.map((option) => option.value), ['auto', 'sendinput', 'vhf']);
  assert.equal(backend.platform, 'windows');
  assert.equal(backend.restartRequired, true);
});

test('capture verification requires observed event-driven KMS, never configuration alone', () => {
  const configured = {
    virtual_display: { ready: true },
    capture_status: { configured_backend: 'kms' },
  };
  assert.equal(linuxCaptureState(configured), 'configured');
  assert.equal(
    linuxCaptureState({
      ...configured,
      capture_status: { ...configured.capture_status, managed_event_driven: true },
    }),
    'configured',
  );
  assert.equal(
    linuxCaptureState({
      ...configured,
      capture_status: { observed_backend: 'kms', managed_event_driven: true },
    }),
    'active',
  );
  assert.equal(linuxCaptureState({}, 'disabled'), 'physical');
  assert.equal(
    linuxCaptureState({ capture_status: { virtual_display_configured: false } }),
    'physical',
  );
  assert.equal(linuxCaptureState({ virtual_display: { ready: false } }), 'unavailable');
  assert.equal(linuxCaptureState({}), 'unknown');
});

test('readiness remains unknown until encoder readiness is known; physical capture does not require virtual outputs', () => {
  assert.equal(hostReadiness(null, false, false), 'unknown');
  assert.equal(hostReadiness({ platform: 'linux' }, false, false), 'unknown');
  const physical = {
    platform: 'linux',
    encoder_status: { state: 'ready' as const },
    virtual_display: { ready: false },
    capture_status: { virtual_display_configured: false },
  };
  assert.equal(hostReadiness(physical, false, false), 'healthy');
  assert.equal(
    hostReadiness(
      { ...physical, capture_status: { virtual_display_configured: true } },
      false,
      false,
    ),
    'warning',
  );
  assert.equal(hostReadiness(physical, true, false), 'streaming');
  assert.equal(hostReadiness(physical, true, true), 'warning');
});

test('acknowledging a save does not swallow edits made after submission', () => {
  const original = { stream_audio: true, mouse: true };
  const submitted = { stream_audio: false };
  const current = { stream_audio: false, mouse: false };
  const baseline = acknowledgeSettings(original, submitted);
  assert.deepEqual(baseline, { stream_audio: false, mouse: true });
  assert.notDeepEqual(baseline, current);
});

test('typed validation catches malformed dimensions, arrays and out-of-range values', () => {
  assert.ok(settingError(settingsFields.get('dd_manual_resolution'), '0x1440'));
  assert.equal(settingError(settingsFields.get('dd_manual_resolution'), '2560x1440'), undefined);
  assert.ok(settingError(settingsFields.get('port'), 999999));
  assert.ok(settingError(settingsFields.get('keybindings'), '{}'));
  assert.equal(settingError(settingsFields.get('keybindings'), '[16, 17]'), undefined);
});

test('network base port bounds protect every derived listener', () => {
  assert.equal(NETWORK_PORT_MIN, 1029);
  assert.equal(NETWORK_PORT_MAX, 65514);
  assert.equal(networkPortError(1028), 'dependent-low');
  assert.equal(networkPortError(1029), undefined);
  assert.deepEqual(
    networkPortRows(1029).map((row) => row.ports),
    ['1024', '1029', '1030', '1050', '1038 - 1040'],
  );
  assert.equal(networkPortError(65514), undefined);
  assert.deepEqual(
    networkPortRows(65514).map((row) => row.ports),
    ['65509', '65514', '65515', '65535', '65523 - 65525'],
  );
  assert.equal(networkPortError(65515), 'dependent-high');
});

test('browser streams share the number of the Web UI unless they get their own port', () => {
  const browserStream = (setting: unknown) =>
    networkPortRows(47989, setting).find((row) => row.note === 'browser-stream');
  for (const setting of ['', null, 47990, '47990'])
    assert.deepEqual(browserStream(setting), {
      protocol: 'udp',
      ports: '47990',
      note: 'browser-stream',
    });
  assert.equal(browserStream(48550)?.ports, '48550');
  // Hosts that can't stream to browsers have no such listener.
  assert.equal(browserStream(undefined), undefined);

  const field = settingsFields.get('webrtc_udp_port');
  const values = { port: 47989 };
  for (const value of ['', 1024, 47990, 47997, 48001, 65535])
    assert.equal(settingError(field, value, values), undefined, String(value));
  for (const value of [0, 1023, 65536, 47990.5, NaN])
    assert.equal(settingError(field, value, values), 'ui.settings.validation.number');
  for (const value of [47998, 47999, 48000])
    assert.equal(settingError(field, value, values), 'ui.settings.validation.moonlight_port');
});

test('the port list names the two ports behind the single one for Moonlight', () => {
  const singlePort = (browserStreamPort?: unknown, on = true) =>
    networkPortRows(47989, browserStreamPort, on)
      .filter((row) => row.note === 'single-port')
      .map((row) => `${row.protocol} ${row.ports}`);
  assert.deepEqual(singlePort(''), ['tcp 47991', 'udp 47990']);
  assert.deepEqual(singlePort(48550), ['tcp 47991', 'udp 48550']);
  // Moonlight doesn't need a host that can stream to browsers.
  assert.deepEqual(singlePort(undefined), ['tcp 47991', 'udp 47990']);
  assert.deepEqual(singlePort('', false), []);
});

test('STUN and TURN servers are accepted the way the host reads them', () => {
  const stun = settingsFields.get('webrtc_stun_servers');
  const turn = settingsFields.get('webrtc_turn_servers');
  for (const value of [
    '',
    'stun.example.com',
    'stun.example.com:19302, 198.51.100.4 stun2.example.com:65535,',
    'STUN:stun.example.com:3478',
    'stun://stun.example.com',
    'stuns:stun.example.com:5349',
    'stun:[2001:db8::1]:3478',
  ])
    assert.equal(settingError(stun, value), undefined, value);
  for (const value of [
    'turn.example.com:3478',
    'turn.example.com?transport=udp,turns:turn.example.com:443?transport=TCP',
    'turn:[2001:db8::1]:3478?transport=tcp',
  ])
    assert.equal(settingError(turn, value), undefined, value);

  const wrong = [
    'https://example.com',
    'example.com:0',
    'example.com:65536',
    'example.com:',
    'example.com:port',
    'example.com/path',
    'example.com?transport=tls',
    '2001:db8::1',
    // The settings file reads a leading bracket as the start of a list.
    '[2001:db8::1]:3478',
    'good.example.com,user:password@example.com',
  ];
  for (const value of [...wrong, 'example.com?transport=tcp', 'turn:example.com'])
    assert.equal(settingError(stun, value), 'ui.settings.validation.stun_servers', value);
  for (const value of [...wrong, 'stun:example.com'])
    assert.equal(settingError(turn, value), 'ui.settings.validation.turn_servers', value);
});

test('the external address and TURN credentials are checked before saving', () => {
  const externalIp = settingsFields.get('external_ip');
  for (const value of ['', '203.0.113.7', ' 203.0.113.7 '])
    assert.equal(settingError(externalIp, value), undefined, value);
  for (const value of ['203.0.113', '203.0.113.256', '203.0.113.7.1', 'pc.example.com', '::1'])
    assert.equal(settingError(externalIp, value), 'ui.settings.validation.ipv4', value);

  for (const key of ['webrtc_turn_username', 'webrtc_turn_password']) {
    const field = settingsFields.get(key);
    for (const value of ['', 'p=a ss[w]ord"\\'])
      assert.equal(settingError(field, value), undefined, value);
    // The settings file would cut the first one short and misread the second.
    for (const value of ['pass#word', '[password'])
      assert.equal(settingError(field, value), 'ui.settings.validation.unsupported_characters');
  }
});

test('invalid, empty, decimal and NaN network drafts show no fabricated listeners', () => {
  for (const value of ['', '1029.5', NaN, null, undefined, 'not-a-port']) {
    assert.equal(parseNetworkPort(value), null);
    assert.deepEqual(networkPortRows(value), []);
  }
  assert.equal(
    settingError(settingsFields.get('port'), ''),
    'ui.settings.validation.port_required',
  );
  assert.equal(
    settingError(settingsFields.get('port'), 1029.5),
    'ui.settings.validation.port_integer',
  );
  assert.equal(
    settingError(settingsFields.get('port'), NaN),
    'ui.settings.validation.port_integer',
  );
});

test('API boolean strings keep disabled preferences disabled', () => {
  for (const value of ['false', 'disabled', '0', false])
    assert.equal(configBoolean(value, true), false);
  for (const value of ['true', 'enabled', '1', true]) assert.equal(configBoolean(value), true);
});

test('every runtime override has an editor or belongs to the adapter pair', async () => {
  const { clientOverrideableKeys } = await import('../configs/settingsSchema.ts');
  for (const key of clientOverrideableKeys)
    assert.ok(key === 'adapter_pnp_id' || settingsFields.has(key), key);
});

test('legacy global configuration is covered by v2 fields or a dedicated integration destination', async () => {
  const { readFileSync } = await import('node:fs');
  const { settingsDestinations } = await import('../configs/settingsSchema.ts');
  const source = readFileSync(
    new URL('../../web-legacy/stores/config.ts', import.meta.url),
    'utf8',
  ).split('] as const satisfies')[0];
  for (const match of source.matchAll(/^      (\w+):/gm)) {
    const key = match[1];
    assert.ok(
      key === 'adapter_pnp_id' ||
        settingsFields.has(key) ||
        settingsDestinations.some((destination) => destination.keys.includes(key)),
      key,
    );
  }
});

test('managed application focus settings are shared across platforms and separate from Playnite', async () => {
  const { settingsCategories, settingsDestinations } = await import('../configs/settingsSchema.ts');
  const focus = settingsCategories.flatMap((category) => category.groups).find((group) => group.id === 'app_focus');
  assert.deepEqual(focus?.fields.map((field) => field.key), [
    'app_focus_attempts', 'app_focus_timeout_secs', 'app_focus_exit_on_first',
  ]);
  for (const field of focus?.fields ?? []) {
    assert.equal(field.platform, undefined);
    assert.ok(!settingsDestinations.some((destination) => destination.keys.includes(field.key)));
  }
});

test('virtual display capacity allows six and stays a bounded global setting', async () => {
  const { settingsDefaults, clientOverrideableKeys } = await import('../configs/settingsSchema.ts');
  const field = settingsFields.get('virtual_display_max_clients');
  assert.equal(settingsDefaults.virtual_display_max_clients, 4);
  assert.equal(field?.min, 1);
  assert.equal(field?.max, 8);
  assert.equal(clientOverrideableKeys.has('virtual_display_max_clients'), false);
  for (const value of [1, 4, 6, 8]) assert.equal(settingError(field, value), undefined);
  for (const value of [0, 9, 5.5, NaN]) assert.ok(settingError(field, value));
});

// The warning also covers virtual screens selected per client or application,
// even when the global display mode is physical.
test('Linux explicit non-KMS capture warns without rejecting the selection', () => {
  for (const capture of ['kwin', 'wlr', 'portal', 'gamescope', 'x11', 'nvfbc']) {
    assert.equal(linuxVirtualCaptureWarning('linux', capture), true);
    assert.equal(settingError(settingsFields.get('capture'), capture), undefined);
  }
  for (const capture of ['', 'kms', undefined]) {
    assert.equal(linuxVirtualCaptureWarning('linux', capture), false);
  }
  assert.equal(linuxVirtualCaptureWarning('windows', 'wgc'), false);
  assert.equal(linuxVirtualCaptureWarning('macos', 'avfoundation'), false);
});

test('client hardware metrics are opt-in and use bounded request sampling', async () => {
  const { settingsDefaults } = await import('../configs/settingsSchema.ts');
  assert.equal(settingsDefaults.hardware_metrics, false);
  assert.equal(settingsDefaults.hardware_metrics_interval, 1000);
  const interval = settingsFields.get('hardware_metrics_interval');
  assert.equal(interval?.min, 500);
  assert.equal(interval?.max, 10000);
  assert.deepEqual(interval?.visibleWhen, { key: 'hardware_metrics', equals: true });
});

test('Guide key binding defaults off, validates integer ranges and is editable per client', async () => {
  const { settingsDefaults, clientOverrideableKeys } = await import('../configs/settingsSchema.ts');
  for (const [key, max] of [['guide_button_key', 255], ['guide_button_controller', 15]] as const) {
    const field = settingsFields.get(key);
    assert.equal(settingsDefaults[key], 0);
    assert.equal(field?.kind, 'number');
    assert.equal(field?.min, 0);
    assert.equal(field?.max, max);
    assert.equal(clientOverrideableKeys.has(key), true);
    for (const value of [0, 1, max]) assert.equal(settingError(field, value), undefined);
    for (const value of [-1, max + 1, 0.5, NaN]) assert.ok(settingError(field, value));
  }
});
