import {createHash} from 'node:crypto';
import {realpathSync, statSync} from 'node:fs';
import {isDeepStrictEqual} from 'node:util';
import {release} from 'node:os';

// Compare private synthetic evidence. Never persist a workstation name,
// volume serial, recording path, participant identifier or relay secret.
export function rehearsalProfile({tools, destination, slots, sample, settings}) {
  if (!sample?.drivers?.length || sample.drivers.some(d => !d) || !(sample.logicalProcessors > 0))
    throw Error('Missing driver or processor measurements');
  const folder = realpathSync.native(destination);
  const info = statSync(folder, {bigint:true});
  if (!info.isDirectory()) throw Error('Select the rehearsal destination directory');
  const folderHash = createHash('sha256').update(JSON.stringify(
    [folder, String(info.dev), String(info.ino)])).digest('hex');
  if (slots.length !== settings.sources || !slots.every(s => s.present && s.iso))
    throw Error('Unexpected armed slot configuration');
  return {
    schemaVersion:1, folderHash, os:release(), logicalProcessors:sample.logicalProcessors,
    drivers:sample.drivers.slice().sort(), settings,
    slots:slots.map(({slot, resolution, fps}) => ({slot, resolution, fps})).sort((a,b) => a.slot - b.slot),
    tools:{commit:tools.commit, build:tools.build, node:tools.node, ffmpeg:tools.ffmpeg, ffprobe:tools.ffprobe},
  };
}

export function matchesRehearsal(prior, profile) {
  return prior?.schemaVersion === 1 && prior.passed === true && prior.rehearsal === true &&
    prior.engine === 'fake' && prior.tools?.dirty === false && prior.profile?.seconds >= 60 &&
    prior.storage?.fits === true && prior.storage.missedDeadlines === 0 &&
    prior.resources?.samples >= 11 && prior.encoders?.length === profile.settings.sources &&
    prior.encoders.every(e => e.encoder === (profile.settings.software ? 'software' : 'hardware') &&
      e.videoLost === 0 && e.videoDropped === 0 && e.audioLostPackets === 0) &&
    isDeepStrictEqual(prior.rehearsalProfile, profile);
}
