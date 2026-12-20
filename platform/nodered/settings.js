// Configuration Node-RED du projet : authentification de l'éditeur et du tableau de bord.
// Les mots de passe viennent du fichier .env (jamais écrits ici).
const env = process.env;
function need(name) {
  if (!env[name]) throw new Error('Variable manquante dans .env : ' + name);
  return env[name];
}
function load(name) {
  const paths = (require.main && require.main.paths ? require.main.paths : []).concat(['/usr/src/node-red/node_modules']);
  return require(require.resolve(name, { paths: paths }));
}
const bcrypt = load('bcryptjs');

module.exports = {
  flowFile: 'flows.json',
  flowFilePretty: true,
  credentialSecret: need('CREDENTIAL_SECRET'),
  uiPort: Number(env.PORT) || 1880,

  // Éditeur Node-RED : identifiant et mot de passe obligatoires
  adminAuth: {
    type: 'credentials',
    users: [{ username: need('NR_ADMIN_USER'), password: bcrypt.hashSync(need('NR_ADMIN_PASSWORD'), 8), permissions: '*' }]
  },
  // Tableau de bord (et toute route HTTP de Node-RED) : identifiant et mot de passe obligatoires
  httpNodeAuth: { user: need('NR_DASH_USER'), pass: bcrypt.hashSync(need('NR_DASH_PASSWORD'), 8) },

  functionGlobalContext: { crypto: require('crypto') },
  exportGlobalContextKeys: false,
  logging: { console: { level: 'info', metrics: false, audit: false } },
  editorTheme: { projects: { enabled: false } }
};
