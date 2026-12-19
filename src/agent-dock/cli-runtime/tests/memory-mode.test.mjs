import {test} from 'node:test';
import assert from 'node:assert/strict';
import {mode} from '../clients/memory-mode.mjs';

test('回执分级', () => {
  assert.equal(mode(true,true,true,false),'pending');
  assert.equal(mode(true,true,false,false),'opening');
  assert.equal(mode(false,true,true,true),'off');
  assert.equal(mode(true,false,false,true),'unverified');
  assert.equal(mode(true,true,true,true),'confirmed');
});
