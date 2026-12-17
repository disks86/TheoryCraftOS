R"PLAYER(
// Runs an H5P activity: what its core library wants to know of the site it is on, and the way back of what the learner did. <script id="state"> has
// {library, content, title, folders}. Only these reports leave the page, and they count for this activity alone.
(() => {
  'use strict';
  const state = JSON.parse(document.getElementById('state').textContent);
  const cc = 'Creative Commons ';
  window.H5PIntegration = {
    baseUrl: location.origin, url: '/package', urlLibraries: '/package', libraryDirectories: state.folders, postUserStatistics: false, saveFreq: false, fullscreenDisabled: 1, hubIsEnabled: false,
    ajax: { setFinished: '', contentUserData: '' }, core: { styles: [], scripts: [] }, loadedJs: [], loadedCss: [], siteUrl: location.origin,
    contents: { 'cid-1': { library: state.library, jsonContent: state.content, fullScreen: '0', url: location.origin + '/', contentUrl: '/package/content', title: state.title, metadata: { title: state.title, license: 'U' },
      displayOptions: { frame: false, export: false, embed: false, copyright: false, icon: false, copy: false }, contentUserData: [{ state: false }] } },
    l10n: { H5P: {
      fullscreen: 'Full screen', disableFullscreen: 'Leave full screen', close: 'Close', cancelLabel: 'Cancel', confirmLabel: 'Confirm', confirmDialogHeader: 'Are you sure?',
      confirmDialogBody: 'Please confirm that you want to go on. This cannot be undone.', size: 'Size', width: 'width', height: 'height', title: 'Title', author: 'Author', year: 'Year', source: 'Source', license: 'License',
      copyrightInformation: 'Rights of use', copyrights: 'Rights of use', noCopyrights: 'Nothing is said about copyright.', thumbnail: 'Small picture', showAdvanced: 'Show more', hideAdvanced: 'Show less', advancedHelp: '',
      download: 'Download', downloadDescription: '', copyrightsDescription: '', embed: 'Embed', embedDescription: '', h5pDescription: '', reuse: 'Reuse', reuseContent: 'Reuse', reuseDescription: '', downloadContent: 'Download',
      copyContent: 'Copy', contentChanged: 'This activity has changed since you last used it.', startingOver: 'You will begin again.', contentCopied: 'Copied', by: 'by', showMore: 'Show more', showLess: 'Show less', subLevel: 'Part',
      licenseU: 'Undisclosed', licenseCCBY: cc + 'Attribution', licenseCCBYSA: cc + 'Attribution-ShareAlike', licenseCCBYND: cc + 'Attribution-NoDerivs', licenseCCBYNC: cc + 'Attribution-NonCommercial',
      licenseCCBYNCSA: cc + 'Attribution-NonCommercial-ShareAlike', licenseCCBYNCND: cc + 'Attribution-NonCommercial-NoDerivs', licenseCC40: '4.0 International', licenseCC30: '3.0 Unported', licenseCC25: '2.5 Generic',
      licenseCC20: '2.0 Generic', licenseCC10: '1.0 Generic', licenseGPL: 'General Public License', licenseV3: 'Version 3', licenseV2: 'Version 2', licenseV1: 'Version 1', licensePD: 'Public Domain',
      licenseCC010: 'CC0 1.0 Public Domain', licensePDM: 'Public Domain Mark', licenseC: 'Copyright', offlineDialogHeader: 'The result could not be kept', offlineDialogBody: '', offlineDialogRetryMessage: '',
      offlineDialogRetryButtonLabel: 'Try again', offlineSuccessfulSubmit: 'The results were kept.', connectionLost: '', connectionReestablished: '', resubmitScores: '' } },
  };
  let slides = 0;
  try {
    const show = JSON.parse(state.content).presentation;
    slides = show && Array.isArray(show.slides) ? show.slides.length : 0;
  } catch (e) { /* (the core says what is wrong with it) */ }
  // The core makes window.H5P; it is listened to when all scripts have run, before it starts the activity.
  document.addEventListener('DOMContentLoaded', () => {
    const H5P = window.H5P;
    if (!H5P || !H5P.externalDispatcher) return;
    H5P.externalDispatcher.on('xAPI', (event) => {
      const said = event.data && event.data.statement, verb = said && said.verb && String(said.verb.id).split('/').pop(), within = said && said.context && said.context.contextActivities;
      // A slide show tells of its end only on its page of results, which not all have: its last slide is the end as well.
      const reached = said && said.object && said.object.definition && said.object.definition.extensions;
      const ended = verb === 'progressed' && slides > 0 && reached && reached['http://id.tincanapi.com/extension/ending-point'] >= slides;
      if (!(ended || ['completed', 'answered', 'passed', 'mastered', 'consumed'].includes(verb)) || (within && within.parent && within.parent.length)) return;
      fetch('/h5p-report', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{"complete":true}' }).catch(() => {});
    });
  });
})();
)PLAYER"
