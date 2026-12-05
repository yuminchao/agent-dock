import {test} from 'node:test';
import assert from 'node:assert/strict';
import {captureOpening} from './capture-core.mjs';
test('opening validates the selected supported version exactly',async()=>{
 for(const version of ['1.17.11','1.19.5','9.9.9']){
 const state={sessionID:'ses_version',clientVersion:version};
 const client={session:{get:async()=>({data:{id:state.sessionID,directory:'project',version}})}};
 const result=await captureOpening(state,client,'project');
 assert.equal(result?.source_version,version==='9.9.9'?undefined:version);
 }
});
import {captureMetadata} from './capture-core.mjs';
test('official metadata stays bound and never reads messages',()=>{
 const state={sessionID:'ses_version',clientVersion:'1.19.5'};
 for(const type of ['busy','idle'])assert.ok(captureMetadata({type:'session.status',properties:{sessionID:state.sessionID,status:{type}}},state,'project'));
 for(const type of ['retry','other'])assert.equal(captureMetadata({type:'session.status',properties:{sessionID:state.sessionID,status:{type}}},state,'project'),null);
 const event={type:'session.updated',properties:{info:{id:state.sessionID,directory:'project',version:'1.19.5',title:''}}};
 assert.ok(captureMetadata(event,state,'project'));
 assert.equal(captureMetadata(event,{...state,sessionID:'other'},'project'),null);
 assert.equal(captureMetadata(event,state,'other'),null);
 assert.ok(captureMetadata(event,{...state,clientVersion:'1.17.11'},'project'));
 assert.equal(captureMetadata(event,{},'project'),null);
});

test('upgraded CLI resumes persisted older session metadata',async()=>{
 const state={sessionID:'ses_version',clientVersion:'1.19.5'};
 const info={id:state.sessionID,directory:'project',version:'1.17.11'};
 assert.equal((await captureOpening(state,{session:{get:async()=>({data:info})}},'project')).source_version,'1.19.5');
});
test('child session cannot open or update an exact restored source',async()=>{
 const state={sessionID:'ses_child',clientVersion:'1.19.5'};
 for(const parentID of ['ses_parent','',false,0,{}]){
 const info={id:state.sessionID,directory:'project',version:'1.17.11',title:'child',parentID};
 assert.equal(await captureOpening(state,{session:{get:async()=>({data:info})}},'project'),null);
 assert.equal(captureMetadata({type:'session.updated',properties:{info}},state,'project'),null);
 }
});
