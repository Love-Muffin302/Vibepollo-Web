export const NETWORK_LISTENER_MIN = 1024;
export const NETWORK_LISTENER_MAX = 65535;
export const NETWORK_MOONLIGHT_PORT = 47989;

// The configured port is the base used by the streaming listeners. Keep every
// derived listener in the unprivileged, valid TCP/UDP port range.
export const NETWORK_PORT_MIN = NETWORK_LISTENER_MIN + 5;
export const NETWORK_PORT_MAX = NETWORK_LISTENER_MAX - 21;

export type NetworkPortError =
  | 'required'
  | 'integer'
  | 'dependent-low'
  | 'dependent-high'
  | 'range';

export interface NetworkPortRow {
  protocol: 'tcp' | 'udp';
  ports: string;
  note?: 'moonlight' | 'web-ui' | 'single-port' | 'browser-stream';
}

export function parseNetworkPort(value: unknown): number | null {
  if (typeof value === 'number') {
    return Number.isSafeInteger(value) ? value : null;
  }
  if (typeof value !== 'string' || !/^\d+$/.test(value.trim())) return null;
  const parsed = Number(value.trim());
  return Number.isSafeInteger(parsed) ? parsed : null;
}

export function networkPortError(value: unknown): NetworkPortError | undefined {
  if (value == null || (typeof value === 'string' && value.trim() === '')) return 'required';
  const port = parseNetworkPort(value);
  if (port === null) return 'integer';
  if (port - 5 < NETWORK_LISTENER_MIN) return 'dependent-low';
  if (port + 21 > NETWORK_LISTENER_MAX) return 'dependent-high';
  if (port < NETWORK_PORT_MIN || port > NETWORK_PORT_MAX) return 'range';
  return undefined;
}

// browserStreamPort is the setting webrtc_udp_port, or undefined for a host that
// can't stream to browsers. singlePort is the setting moonlight_single_port.
export function networkPortRows(
  value: unknown,
  browserStreamPort?: unknown,
  singlePort = false,
): NetworkPortRow[] {
  if (networkPortError(value)) return [];
  const port = parseNetworkPort(value);
  if (port === null) return [];
  const rows: NetworkPortRow[] = [
    { protocol: 'tcp', ports: String(port - 5) },
    { protocol: 'tcp', ports: String(port), note: 'moonlight' },
    { protocol: 'tcp', ports: String(port + 1), note: 'web-ui' },
    { protocol: 'tcp', ports: String(port + 21) },
    { protocol: 'udp', ports: `${port + 9} - ${port + 11}` },
  ];
  // Empty means the number of the Web UI.
  const sharedPort = String(parseNetworkPort(browserStreamPort) ?? port + 1);
  if (singlePort) {
    rows.push(
      { protocol: 'tcp', ports: String(port + 2), note: 'single-port' },
      { protocol: 'udp', ports: sharedPort, note: 'single-port' },
    );
  }
  if (browserStreamPort !== undefined) {
    rows.push({ protocol: 'udp', ports: sharedPort, note: 'browser-stream' });
  }
  return rows;
}

export function isMoonlightUdpPort(value: unknown, basePort: unknown): boolean {
  const offset = Number(value) - Number(basePort);
  return offset >= 9 && offset <= 11;
}

export function isIpv4Address(value: string): boolean {
  const parts = value.trim().split('.');
  return parts.length === 4 && parts.every((part) => /^\d{1,3}$/.test(part) && Number(part) <= 255);
}

// What the host understands (parse_server in src/webrtc_ice.cpp): a name or
// address with an optional port, or a complete STUN or TURN URL.
const serverPatterns = {
  stun: /^(stuns?:(\/\/)?)?([\w.-]+|\[[\da-f:.]+\])(:(?<port>\d{1,5}))?$/i,
  turn: /^(turns?:(\/\/)?)?([\w.-]+|\[[\da-f:.]+\])(:(?<port>\d{1,5}))?(\?transport=(udp|tcp))?$/i,
};

export function isServerList(value: string, kind: 'stun' | 'turn'): boolean {
  // The settings file would take a value that starts with a bracket for a list.
  if (value.trim().startsWith('[')) return false;
  return value
    .split(/[\s,]+/)
    .filter(Boolean)
    .every((entry) => {
      const match = serverPatterns[kind].exec(entry);
      if (!match) return false;
      const port = Number(match.groups?.port ?? 3478);
      return port >= 1 && port <= 65535;
    });
}

export function networkPortErrorKey(error: NetworkPortError | undefined): string | undefined {
  if (!error) return undefined;
  return `ui.settings.validation.port_${error.replace('-', '_')}`;
}
