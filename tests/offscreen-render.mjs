import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import { access, mkdtemp, readFile, rm,writeFile,mkdir,copyFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { promisify } from 'node:util';
import { inflateSync } from 'node:zlib';

const run = promisify(execFile);
const executable = resolve(process.argv[2] || 'build/staged/FatFishBox.exe');
const folder = await mkdtemp(join(tmpdir(), 'fatfish-render-'));
const env = { ...process.env, FATFISHBOX_DATA_DIR: folder, FATFISHBOX_LEGACY_STATE_DIR: join(folder, 'legacy') };
delete env.DSH_WORKERS_CONFIG;

function readPng(png) {
    assert.deepEqual([...png.subarray(0, 8)], [137, 80, 78, 71, 13, 10, 26, 10]);
    const imageData = [];
    for (let offset = 8; offset + 12 <= png.length;) {
        const length = png.readUInt32BE(offset);
        if (png.toString('ascii', offset + 4, offset + 8) === 'IDAT')
            imageData.push(png.subarray(offset + 8, offset + 8 + length));
        offset += 12 + length;
    }
    return {
        width: png.readUInt32BE(16),
        height: png.readUInt32BE(20),
        depth: png[24],
        colorType: png[25],
        interlace: png[28],
        data: inflateSync(Buffer.concat(imageData)),
    };
}

function rgba(image) {
    assert.deepEqual([image.depth, image.colorType, image.interlace], [8, 6, 0]);
    const stride = image.width * 4;
    const pixels = Buffer.alloc(stride * image.height);
    for (let y = 0; y < image.height; ++y) {
        const source = y * (stride + 1);
        const filter = image.data[source];
        assert(filter <= 4);
        for (let x = 0; x < stride; ++x) {
            const target = y * stride + x;
            const left = x >= 4 ? pixels[target - 4] : 0;
            const above = y > 0 ? pixels[target - stride] : 0;
            const diagonal = y > 0 && x >= 4 ? pixels[target - stride - 4] : 0;
            const prediction = left + above - diagonal;
            const a = Math.abs(prediction - left), b = Math.abs(prediction - above), c = Math.abs(prediction - diagonal);
            const paeth = a <= b && a <= c ? left : b <= c ? above : diagonal;
            const adjustment = [0, left, above, (left + above) >> 1, paeth][filter];
            pixels[target] = (image.data[source + x + 1] + adjustment) & 255;
        }
    }
    return pixels;
}

async function render(page, width, height, dpi, theme, scroll) {
    const name = [page, dpi, width, theme, scroll].filter(value => value !== undefined).join('-') + '.png';
    const output = join(folder, name);
    const args = [page, output, ...[width, height, dpi, theme, scroll]
        .filter(value => value !== undefined).map(String)];
    await run(executable, ['--render-offscreen', ...args], { env, windowsHide: true, timeout: 15000 });
    if (process.env.FATFISH_RENDER_EVIDENCE) {
        await mkdir(process.env.FATFISH_RENDER_EVIDENCE, { recursive: true });
        await copyFile(output, join(process.env.FATFISH_RENDER_EVIDENCE, name));
    }
    const image = readPng(await readFile(output));
    assert.equal(image.width, width);
    assert.equal(image.height, height);
    return image;
}

try {
    for (const [page, width, height, dpi] of [
        ['settings', 740, 520, 96],
        ['settings', 925, 650, 120],
        ['sessions', 1100, 720, 96],
        ['pools', 1100, 720, 96],
        ['queues', 740, 520, 96],
        ['onboarding', 740, 520, 96],
        ['onboarding', 925, 650, 120],
        ['sessions', 740, 520, 96],
        ['sessions', 925, 650, 120],
    ]) {
        const { data: pixels } = await render(page, width, height, dpi);
        assert(pixels.length >= width * height);
        assert(new Set(pixels).size > 16, 'render should contain more than a flat background');
    }
    const statePath=join(folder,'state.json'),teamPath=join(folder,'teams.json');
    const state=JSON.parse(await readFile(statePath,'utf8'));
    state.desktopSettingsExpanders = { appearance: true, general: true, dsh: true };
    const team={settings:{revision:0,totalConcurrency:8,developerConcurrency:4,reviewerConcurrency:2,leadPool:'',developerPool:'',reviewerPool:'',integratorPool:''},projects:{},requests:{}};
    const queueId=state.legacyQueueId,projectId='queue-render-fixture';
    team.projects[projectId]={projectId,queueId,title:'队列团队',workspace:folder,baseSha:'1'.repeat(40),status:'running',charterVersion:1,updated:Date.now(),sequence:0,
        runtimeErrors:{fixture:{operation:'observe_session',scope:'fixture-session',message:'DSH 暂时不可用，正在自动重试',lastFailureAt:Date.now(),retryAt:Date.now()+2000}},
        domains:{feature:{domainId:'feature',name:'功能实现',mission:'按验收条件完成开发与独立审查',state:'waiting'}},jobs:{},
        decisions:{question:{decisionId:'question',state:'open',question:'公共接口如何保持兼容？',recommendation:'保留旧格式读取'}}};
    const managerId='render-manager',workerId='render-worker';
    state.sessions[managerId]={id:managerId,queueId,title:'项目经理 · 完成页面修复计划',workspace:folder,role:'lead',teamProjectId:projectId,
        status:'running',created:1,updated:2,processed:false,model:'经理模型',provider:'fixture'};
    state.sessions[workerId]={id:workerId,queueId,title:'修复列表页面布局',workspace:folder,role:'developer',teamProjectId:projectId,
        status:'running',created:1,updated:2,processed:false,model:'开发模型',provider:'fixture'};
    team.projects[projectId].jobs={lead:{jobId:'lead',domainId:'feature',role:'lead',state:'running',sessionId:managerId,created:1}};
    state.settings.accounts={fixture:{name:'Google 账号',provider:'fixture'},peer:{name:'GitHub 账号',provider:'peer'}};
    state.settings.pools={one:{id:'one',provider:'fixture',model:'hy4-flash-free',name:'Hy4 Flash Free',enabled:true,concurrency:10,effort:'high',efforts:['low','medium','high']},two:{id:'two',provider:'fixture',model:'other',name:'第二个可选模型',enabled:false,concurrency:10,effort:'',efforts:[]},three:{id:'three',provider:'peer',model:'hy4-flash-free',name:'Hy4 Flash Free',enabled:true,concurrency:10,effort:'high',efforts:['low','high']}};
    for (let index = 0; index < 6; ++index) {
        const id = `extended-${index}`;
        state.settings.pools[id] = { ...state.settings.pools.two, id, model: id, name: `可选模型 ${index + 1}` };
    }
    await writeFile(statePath,JSON.stringify(state));
    await writeFile(teamPath,JSON.stringify(team));
    for(const page of ['sessions','pools','queues','onboarding','onboarding-models','onboarding-queue','onboarding-start','settings']) for(const [width,height,dpi] of [[740,520,96],[1100,720,96],[925,650,120]]) {
        await render(page, width, height, dpi);
    }
    for (const [page, width, height, dpi, theme, top, bottomMargin] of [
        ['settings', 1240, 850, 96, 'light', 96, 29],
        ['settings', 925, 650, 120, 'dark', 96, 29],
        ['pools', 1240, 850, 96, 'light', 166, 30],
        ['onboarding', 740, 520, 96, 'dark', 136, 85],
        ['onboarding-models', 925, 650, 120, 'dark', 173, 85],
    ]) {
        const start = rgba(await render(page, width, height, dpi, theme, 0));
        const head = Math.floor(top * dpi / 96) * width * 4;
        const tail = (height - Math.floor(bottomMargin * dpi / 96)) * width * 4;
        for (const scroll of [47, 100]) {
            const frame = rgba(await render(page, width, height, dpi, theme, scroll));
            assert(start.subarray(0, head).equals(frame.subarray(0, head)), `${page}: scrolling must leave the header clear`);
            assert(start.subarray(tail).equals(frame.subarray(tail)), `${page}: scrolling must leave the footer clear`);
            assert(!start.subarray(head, tail).equals(frame.subarray(head, tail)), `${page}: content must scroll`);
            if (page === 'settings' && dpi === 96) {
                for (let y = 350; y < 800; ++y) {
                    const pixel = x => frame.readUInt32LE((y * width + x) * 4);
                    for (let x = width - 30; x < width - 26; ++x)
                        assert.equal(pixel(x), pixel(width - 36), `settings: stray scrollbar beside the about card at ${x},${y}`);
                }
            }
        }
    }
    const invalid = join(folder, 'invalid.png');
    await assert.rejects(run(executable, ['--render-offscreen', 'unknown', invalid],
        { env, windowsHide: true, timeout: 15000 }), { code: 1 });
    await assert.rejects(access(invalid), { code: 'ENOENT' });
    console.log('Offscreen rendering and scroll clipping passed at 100% and 125% scale.');
} finally {
    await rm(folder, { recursive: true, force: true });
}
