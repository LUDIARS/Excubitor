import { FORBIDDEN_MEMBERSHIPS, TEST_ROLE } from '../role.js';

export default {
  post: (result: string, verifier: string) =>
    result.includes(`CREATE ROLE ${TEST_ROLE} LOGIN CREATEDB NOSUPERUSER NOCREATEROLE NOREPLICATION NOBYPASSRLS INHERIT PASSWORD '${verifier}';`)
    && verifier.startsWith('SCRAM-SHA-256$')
    && !/\bGRANT\s+pg_/i.test(result)
    && FORBIDDEN_MEMBERSHIPS.every((role) => !result.includes(role))
    && /REVOKE CONNECT, TEMPORARY ON DATABASE postgres FROM PUBLIC;/.test(result),
};
