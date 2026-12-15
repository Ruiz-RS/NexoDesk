import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

import {
  SUPPORTED_LANGUAGES,
  detectBrowserLanguage,
  getLanguage,
  localizeError,
  localizeUnexpectedResponse,
  setLanguage,
  t,
} from '../web/i18n.js';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

test('Spanish is the default language and setLanguage switches cleanly', () => {
  assert.equal(detectBrowserLanguage(), 'es');
  assert.equal(getLanguage(), 'es');
  assert.equal(t('conn.connect'), 'Conectar');
  assert.equal(t('toolbar.display'), 'Pantalla');
  assert.equal(t('panel.language'), 'Idioma');

  assert.equal(setLanguage('en'), 'en');
  assert.equal(t('conn.connect'), 'Connect');
  assert.equal(t('toolbar.display'), 'Display');

  assert.equal(setLanguage('es'), 'es');
  assert.equal(getLanguage(), 'es');
  assert.ok(SUPPORTED_LANGUAGES.some(([code]) => code === 'es'));
});

test('localizeError and localizeUnexpectedResponse return Spanish messages by default', () => {
  setLanguage('es');
  const vddMsg = localizeError('', 'vdd-not-installed', 400);
  assert.match(vddMsg, /NexoDesk/);
  assert.match(vddMsg, /pantalla virtual/i);
  assert.match(localizeError('', 'reverse-control', 409), /Otro dispositivo/);
  assert.match(localizeUnexpectedResponse(502), /502/);
});

test('web assets use NexoDesk branding without legacy TailRemote references', () => {
  const files = [
    'web/index.html',
    'web/viewer.webmanifest',
    'web/i18n.js',
    'web/app.js',
    'web/overlay.js',
    'web/session.js',
  ];
  for (const rel of files) {
    const content = fs.readFileSync(path.join(ROOT, rel), 'utf8');
    assert.doesNotMatch(content, /TailRemote|tailremote\.com|tailremote\./i, `Legacy brand found in ${rel}`);
  }
});
