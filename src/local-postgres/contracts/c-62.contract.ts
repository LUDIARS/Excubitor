export default {
  post: (result: string, passwords: ReadonlyMap<string, string>) =>
    [...passwords.values()].every((password) => !result.includes(password))
    && [...passwords.keys()].every((role) => result.includes(`ALTER ROLE ${role} PASSWORD 'SCRAM-SHA-256$`)),
};
