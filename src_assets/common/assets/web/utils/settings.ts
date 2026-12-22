import type { SettingsField } from '../configs/settingsSchema.ts';
import {
  isIpv4Address,
  isMoonlightUdpPort,
  isServerList,
  networkPortError,
  networkPortErrorKey,
} from './network.ts';

export function acknowledgeSettings(
  original: Record<string, unknown>,
  submitted: Record<string, unknown>,
): Record<string, unknown> {
  return { ...original, ...submitted };
}

export function settingError(
  field: SettingsField | undefined,
  value: unknown,
  values: Record<string, unknown> = {},
): string | undefined {
  if (!field) return;
  if (field.key === 'port') return networkPortErrorKey(networkPortError(value));
  if (value === '' || value == null) return;
  if (field.kind === 'number' || field.kind === 'duration') {
    const number = Number(value);
    if (
      !Number.isFinite(number) ||
      ([
        'virtual_display_max_clients',
        'guide_button_key',
        'guide_button_controller',
        'webrtc_udp_port',
      ].includes(field.key) &&
        !Number.isInteger(number)) ||
      (field.min != null && number < field.min) ||
      (field.max != null && number > field.max)
    )
      return 'ui.settings.validation.number';
  }
  if (field.key === 'dd_manual_resolution' && !/^[1-9]\d*x[1-9]\d*$/i.test(String(value).trim()))
    return 'ui.settings.validation.resolution';
  if (field.key === 'external_ip' && !isIpv4Address(String(value)))
    return 'ui.settings.validation.ipv4';
  if (field.key === 'webrtc_udp_port' && isMoonlightUdpPort(value, values.port))
    return 'ui.settings.validation.moonlight_port';
  if (field.key === 'webrtc_stun_servers' && !isServerList(String(value), 'stun'))
    return 'ui.settings.validation.stun_servers';
  if (field.key === 'webrtc_turn_servers' && !isServerList(String(value), 'turn'))
    return 'ui.settings.validation.turn_servers';
  // The settings file ends a value at a # and takes a leading [ for the start of a list.
  if (
    ['webrtc_turn_username', 'webrtc_turn_password'].includes(field.key) &&
    /#|^\s*\[/.test(String(value))
  )
    return 'ui.settings.validation.unsupported_characters';
  if (['keybindings', 'dd_snapshot_exclude_devices'].includes(field.key)) {
    try {
      if (!Array.isArray(typeof value === 'string' ? JSON.parse(value) : value))
        return 'ui.settings.validation.array';
    } catch {
      return 'ui.settings.validation.array';
    }
  }
}

export function configBoolean(value: unknown, fallback = false): boolean {
  if (value == null) return fallback;
  return (
    value === true || ['1', 'true', 'enabled', 'yes', 'on'].includes(String(value).toLowerCase())
  );
}

export function linuxVirtualCaptureWarning(platform: string, capture: unknown): boolean {
  return (
    platform.toLowerCase() === 'linux' &&
    typeof capture === 'string' &&
    capture !== '' &&
    capture !== 'kms'
  );
}
