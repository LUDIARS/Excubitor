import { LOG_SETTINGS } from '../../local-postgres/cluster-config.js';
import { TEST_CLUSTER_NAME } from '../config.js';

export default {
  post: (result: Record<string, string>, port: number) =>
    result.listen_addresses === "'127.0.0.1'"
    && result.port === String(port)
    && result.password_encryption === "'scram-sha-256'"
    && result.cluster_name === `'${TEST_CLUSTER_NAME}'`
    && Object.entries(LOG_SETTINGS).every(([key, value]) => result[key] === value),
};
