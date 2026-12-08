import type { ClusterConfig } from '../cluster-config.js';

const REQUIRED: Record<string, string> = {
  listen_addresses: "'127.0.0.1'",
  password_encryption: "'scram-sha-256'",
  wal_recycle: 'off',
  log_statement: "'none'",
  log_min_duration_statement: '-1',
  log_parameter_max_length: '0',
  log_parameter_max_length_on_error: '0',
  log_min_error_statement: "'panic'",
  log_min_messages: "'log'",
  log_error_verbosity: "'terse'",
};

export default {
  post: (result: ClusterConfig, port: number) => {
    const hostLines = result.hba.split('\n').filter((line) => line.trim() !== '' && !line.startsWith('#'));
    return result.settings.port === String(port)
      && Object.entries(REQUIRED).every(([key, value]) => result.settings[key] === value)
      && hostLines.length === 2
      && hostLines.every((line) => /^host\s+all\s+all\s+(127\.0\.0\.1\/32|::1\/128)\s+scram-sha-256$/.test(line));
  },
};
