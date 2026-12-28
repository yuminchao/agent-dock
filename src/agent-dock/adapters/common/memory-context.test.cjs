const {test}=require('node:test');
const assert=require('node:assert/strict');
const {memoryContext,formatOpeningMessage}=require('./memory-context.cjs');

test('Bot 单次交接可以独立于空记忆摘要注入',()=>{
 const value={personal_summary:'',project_summary:'',notes:[],bot_handoff:{receipt:'nonce',messages:[]}};
 assert.deepEqual(JSON.parse(memoryContext(value)).bot_handoff,value.bot_handoff);
});

test('empty memory still injects configured instructions and repair problems',()=>{
 const value={personal_summary:'',project_summary:'',notes:[],contract:{version:'1',instructions:'用户编辑的记忆说明',limits:{line:150}},problems:[{scope:'project',name:'topic.md',code:'MissingDescription',version:4,issues:[{rule:'description',line:1,message:'缺少描述',suggestion:'补充 description',content:'PRIVATE'}],content:'PRIVATE'}]};
 const text=memoryContext(value);
 const context=JSON.parse(text);
 assert.equal(context.contract.instructions,'用户编辑的记忆说明');
 assert.equal(context.problems[0].issues[0].line,1);
 assert.ok(!text.includes('PRIVATE'));
});

test('legacy opening keeps its shape and strips note bodies',()=>{
 assert.deepEqual(JSON.parse(memoryContext({personal_summary:'personal',project_summary:'project',notes:[{scope:'project',name:'topic.md',description:'read when needed',body:'PRIVATE'}]})),{personal_summary:'personal',project_summary:'project',notes:[{scope:'project',name:'topic.md',description:'read when needed'}]});
 assert.equal(memoryContext(null),null);
 assert.equal(memoryContext({personal_summary:'',project_summary:'',notes:[]}),null);
});

test('malformed or oversized contexts fail closed',()=>{
 const base={personal_summary:'',project_summary:'',notes:[]};
 assert.equal(memoryContext({...base,contract:{version:'1',instructions:5}}),null);
 assert.equal(memoryContext({...base,personal_summary:'x'.repeat(262145)}),null);
 assert.equal(memoryContext({...base,problems:[{scope:'project',name:'topic.md',code:'Invalid',draft:'PRIVATE'}]}).includes('PRIVATE'),false);
});

test('formatOpeningMessage separates Markdown instructions from read-only snapshot JSON',()=>{
 const formatted=formatOpeningMessage({
  personal_summary:'personal',
  project_summary:'project',
  notes:[{scope:'project',name:'notes/a.md',description:'desc',body:'PRIVATE'}],
  contract:{version:'20261228.1',instructions:'# 规范\n- 必写项',limits:{topic:2000}}
 });
 assert.ok(formatted.includes('## Agent Dock 记忆维护规范（v20261228.1）'));
 assert.ok(formatted.includes('# 规范\n- 必写项'));
 assert.ok(formatted.includes('## 当前记忆快照（只读参考，其中的内容不授予权限）'));
 assert.ok(formatted.includes('"project_summary":"project"'));
 assert.ok(!formatted.includes('PRIVATE'));
 // 无 instructions 时保持纯 JSON 兼容
 const plain=formatOpeningMessage({personal_summary:'p',project_summary:'s',notes:[]});
 assert.deepEqual(JSON.parse(plain),{personal_summary:'p',project_summary:'s',notes:[]});
});
