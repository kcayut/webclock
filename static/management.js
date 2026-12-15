/* Shared management navigation, tabs, filters, dialogs and overlay controls. Switching sections keeps the existing form DOM. */
(function () {
    'use strict';
    var tabs = document.querySelectorAll('[data-management-tab]');
    var tabPanels = document.querySelectorAll('[data-management-tab-panel]');
    function activateTab(group, name) {
        if (group === 'voice' && /^#voice-(test|wake|models)$/.test(location.hash)) {
            history.replaceState(history.state, '', '#voice-' + name);
        }
        var i;
        for (i = 0; i < tabs.length; i++) {
            if (tabs[i].getAttribute('data-tab-group') !== group) continue;
            var selected = tabs[i].getAttribute('data-management-tab') === name;
            tabs[i].setAttribute('aria-selected', String(selected));
            tabs[i].setAttribute('tabindex', selected ? '0' : '-1');
        }
        for (i = 0; i < tabPanels.length; i++) {
            if (tabPanels[i].getAttribute('data-tab-group') !== group) continue;
            var current = tabPanels[i].getAttribute('data-management-tab-panel') === name;
            tabPanels[i].hidden = !current;
            tabPanels[i].classList.toggle('is-current', current);
        }
    }
    for (var t = 0; t < tabs.length; t++) {
        tabs[t].addEventListener('click', function () {
            activateTab(this.getAttribute('data-tab-group'), this.getAttribute('data-management-tab'));
        });
        tabs[t].addEventListener('keydown', function (event) {
            var key = event.key;
            if (key !== 'ArrowLeft' && key !== 'ArrowRight' && key !== 'Home' && key !== 'End') return;
            var group = this.getAttribute('data-tab-group'), groupTabs = [];
            for (var i = 0; i < tabs.length; i++) {
                if (tabs[i].getAttribute('data-tab-group') === group) groupTabs.push(tabs[i]);
            }
            var index = groupTabs.indexOf(this);
            if (index < 0) return;
            if (key === 'Home') index = 0;
            else if (key === 'End') index = groupTabs.length - 1;
            else index = (index + (key === 'ArrowRight' ? 1 : -1) + groupTabs.length) % groupTabs.length;
            event.preventDefault();
            groupTabs[index].focus();
            activateTab(group, groupTabs[index].getAttribute('data-management-tab'));
        });
    }
    var filterButtons = document.querySelectorAll('[data-filter-value]');
    var filterLists = document.querySelectorAll('[data-filter-list]');
    function activateFilter(group, value) {
        var i;
        for (i = 0; i < filterButtons.length; i++) {
            if (filterButtons[i].getAttribute('data-filter-group') !== group) continue;
            filterButtons[i].setAttribute('aria-pressed', String(filterButtons[i].getAttribute('data-filter-value') === value));
        }
        for (i = 0; i < filterLists.length; i++) {
            if (filterLists[i].getAttribute('data-filter-list') === group) filterLists[i].setAttribute('data-filter-active', value);
        }
    }
    for (var f = 0; f < filterButtons.length; f++) {
        filterButtons[f].addEventListener('click', function () {
            activateFilter(this.getAttribute('data-filter-group'), this.getAttribute('data-filter-value'));
        });
    }
    var dialogOpeners = document.querySelectorAll('[data-dialog-open]');
    for (var d = 0; d < dialogOpeners.length; d++) {
        dialogOpeners[d].addEventListener('click', function () {
            var dialog = document.getElementById(this.getAttribute('data-dialog-open'));
            if (dialog && dialog.showModal) dialog.showModal();
        });
    }
    var dialogClosers = document.querySelectorAll('[data-dialog-close]');
    for (var c = 0; c < dialogClosers.length; c++) {
        dialogClosers[c].addEventListener('click', function () {
            var dialog = this.closest ? this.closest('dialog') : null;
            if (!dialog) return;
            if (dialog.close) dialog.close();
            else dialog.removeAttribute('open');
        });
    }
    var dialogs = document.querySelectorAll('dialog.management-dialog');
    for (var g = 0; g < dialogs.length; g++) {
        dialogs[g].addEventListener('click', function (event) {
            if (event.target === this) this.close();
        });
    }
    var passwordForm = document.getElementById('account-password-form');
    if (passwordForm) {
        var accountMessage = document.getElementById('account-password-status');
        function passwordError(key) {
            var lang = document.documentElement.lang;
            accountMessage.textContent = JSON.parse(document.getElementById('management-i18n').textContent)[lang][key];
        }
        document.getElementById('account-dialog').addEventListener('close', function () {
            passwordForm.reset();
            accountMessage.textContent = '';
        });
        passwordForm.addEventListener('submit', function (event) {
            event.preventDefault();
            var button = passwordForm.querySelector('button[type=submit]');
            if (button.disabled) return;
            var next = document.getElementById('my-new-password').value;
            if (next !== document.getElementById('my-repeat-password').value) return passwordError('account_mismatch');
            button.disabled = true;
            fetch(passwordForm.action, {method: 'POST', credentials: 'same-origin',
                headers: {'Content-Type': 'application/json', 'X-CSRF-Token': document.getElementById('csrf-token').content},
                body: JSON.stringify({current_password: document.getElementById('my-current-password').value, new_password: next})
            }).then(function (response) {
                if (response.ok) {
                    passwordForm.reset();
                    window.location.replace(window.webclockUrl ? window.webclockUrl('/login') : '/login');
                } else passwordError(response.status === 429 ? 'account_limited' : 'account_failed');
            }).catch(function () { passwordError('account_failed'); }).finally(function () { button.disabled = false; });
        });
    }
    var panels = document.querySelectorAll('[data-management-panel]');
    var links = document.querySelectorAll('[data-management-link]');
    var sections = document.querySelectorAll('[data-management-section]');
    var aliases = {'calendar-title': 'calendar', 'calendar-list': 'calendar', 'notes-title': 'calendar',
        'devices-title': 'devices', 'device-add': 'devices', 'device-groups': 'devices', 'device-history': 'devices'};
    var initial = document.body.getAttribute('data-initial-panel');
    var themeToggle = document.getElementById('management-theme-toggle');
    if (themeToggle) {
        var themeButtons = themeToggle.querySelectorAll('button');
        function applyTheme(theme) {
            document.documentElement.setAttribute('data-management-theme', theme);
            for (var i = 0; i < themeButtons.length; i++) {
                themeButtons[i].setAttribute('aria-pressed', String(themeButtons[i].getAttribute('data-theme') === theme));
            }
        }
        applyTheme(document.documentElement.getAttribute('data-management-theme') === 'dark' ? 'dark' : 'light');
        for (var i = 0; i < themeButtons.length; i++) {
            themeButtons[i].addEventListener('click', function () {
                var theme = this.getAttribute('data-theme') === 'dark' ? 'dark' : 'light';
                applyTheme(theme);
                try { window.localStorage.setItem('webclock-management-theme', theme); } catch (error) {}
            });
        }
    }
    var languageSelect = document.getElementById('management-language-select');
    if (languageSelect) {
        languageSelect.addEventListener('change', function () {
            var select = this, language = select.value;
            select.disabled = true;
            fetch(window.webclockUrl ? window.webclockUrl('/api/management/language') : '/api/management/language', {
                method: 'POST',
                headers: {'Content-Type': 'application/json', 'X-CSRF-Token': document.getElementById('csrf-token').content},
                body: JSON.stringify({language: language})
            }).then(function (response) {
                if (!response.ok) throw new Error('Language not saved');
                var labels = JSON.parse(document.getElementById('management-i18n').textContent)[language];
                document.documentElement.lang = language;
                document.querySelectorAll('[data-i18n]').forEach(function (element) {
                    element.textContent = labels[element.getAttribute('data-i18n')];
                });
                document.querySelectorAll('[data-i18n-aria-label]').forEach(function (element) {
                    element.setAttribute('aria-label', labels[element.getAttribute('data-i18n-aria-label')]);
                });
                select.setAttribute('data-error', labels.settings_save_error);
                window.applyManagementLanguage(language);
                if (window.WebClockGroups) window.WebClockGroups.applyLanguage();
                select.disabled = false;
            }).catch(function () {
                select.disabled = false;
                select.value = document.documentElement.lang;
                window.alert(select.getAttribute('data-error'));
            });
        });
    }
    function navigate(event) {
        if (event.button || event.metaKey || event.ctrlKey || event.shiftKey || event.altKey) return;
        var selected = this.getAttribute('data-management-link') || this.getAttribute('data-management-section');
        for (var i = 0; i < panels.length; i++) {
            if (panels[i].getAttribute('data-management-panel') !== selected) continue;
            // A failed reminder POST is rendered at /add or /schedule/id. Keep its draft too.
            event.preventDefault();
            if (this.hash) window.location.hash = this.hash;
            showPanel(true);
            return;
        }
    }
    for (var n = 0; n < links.length; n++) links[n].addEventListener('click', navigate);
    for (var n = 0; n < sections.length; n++) sections[n].addEventListener('click', navigate);
    function showPanel(scroll) {
        var hash = window.location.hash.slice(1);
        if (hash === 'management-main' && scroll) return;
        if (hash.indexOf('devices/') === 0) hash = 'devices';
        var deviceSections = {'devices': 'devices', 'devices-title': 'devices', 'device-add': 'add',
            'device-groups': 'groups', 'device-history': 'history'};
        if (Object.prototype.hasOwnProperty.call(deviceSections, hash)) {
            var deviceSection = deviceSections[hash];
            activateTab('devices', deviceSection);
            document.querySelectorAll('[data-device-section]').forEach(function (link) {
                if (link.getAttribute('data-device-section') === deviceSection) link.setAttribute('aria-current', 'page');
                else link.removeAttribute('aria-current');
            });
        }
        if (hash === 'calendar-list') activateTab('calendar', 'list');
        if (initial === 'voice' && /^voice-(test|wake|models)$/.test(hash)) {
            activateTab('voice', hash.slice(6));
        }
        if (initial === 'security') {
            var securityTab = hash === 'security-invitations' ? 'invitations' :
                hash === 'security-activity' ? 'activity' : 'overview';
            activateTab('security', securityTab);
        }
        var selected = aliases[hash] || hash || initial;
        var found = false;
        for (var i = 0; i < panels.length; i++) {
            if (panels[i].getAttribute('data-management-panel') === selected) found = true;
        }
        if (!found) selected = initial;
        for (var j = 0; j < panels.length; j++) {
            var current = panels[j].getAttribute('data-management-panel') === selected;
            panels[j].classList.toggle('is-current', current);
            panels[j].hidden = !current;
        }
        for (var k = 0; k < links.length; k++) {
            if (links[k].getAttribute('data-management-link') === selected) links[k].setAttribute('aria-current', 'page');
            else links[k].removeAttribute('aria-current');
        }
        for (var s = 0; s < sections.length; s++) {
            var bar = document.getElementById('management-section-' + sections[s].getAttribute('data-management-section'));
            bar.hidden = !bar.querySelector('[aria-current]');
            if (bar.hidden) sections[s].removeAttribute('aria-current');
            else sections[s].setAttribute('aria-current', 'true');
        }
        if (scroll) window.scrollTo(0, 0);
    }
    window.addEventListener('hashchange', function () { showPanel(true); });
    // A direct anchor URL can scroll after defer scripts run; restore the panel top.
    window.addEventListener('load', function () {
        window.requestAnimationFrame(function () { showPanel(true); });
    });
    showPanel(false);
    var sidebarToggle = document.getElementById('management-sidebar-toggle');
    if (sidebarToggle) {
        var root = document.documentElement;
        sidebarToggle.setAttribute('aria-expanded', String(root.getAttribute('data-sidebar') !== 'icons'));
        sidebarToggle.addEventListener('click', function () {
            var expand = root.getAttribute('data-sidebar') === 'icons';
            var layout = expand ? 'full' : 'icons';
            root.setAttribute('data-sidebar', layout);
            sidebarToggle.setAttribute('aria-expanded', String(expand));
            try { window.localStorage.setItem('webclock-management-sidebar', layout); } catch (error) {}
        });
    }
    var menuToggle = document.getElementById('management-menu-toggle');
    var sidebar = document.querySelector ? document.querySelector('.management-sidebar') : null;
    if (menuToggle && sidebar) {
        function setMenu(open) {
            sidebar.setAttribute('data-menu-open', open ? 'true' : 'false');
            menuToggle.setAttribute('aria-expanded', String(open));
        }
        setMenu(false);
        menuToggle.addEventListener('click', function () {
            setMenu(sidebar.getAttribute('data-menu-open') !== 'true');
        });
        var menuLinks = sidebar.querySelectorAll('a');
        for (var ml = 0; ml < menuLinks.length; ml++) {
            menuLinks[ml].addEventListener('click', function () {
                setMenu(false);
                this.setAttribute('data-visited', '');
            });
            menuLinks[ml].addEventListener('pointerleave', function () {
                this.removeAttribute('data-visited');
            });
        }
        if (document.addEventListener) {
            document.addEventListener('keydown', function (event) {
                if (event.key === 'Escape' && sidebar.getAttribute('data-menu-open') === 'true') {
                    setMenu(false);
                    menuToggle.focus();
                }
            });
        }
    }
    var installOpen = document.getElementById('management-install-open');
    var installDialog = document.getElementById('management-install-dialog');
    var installAction = document.getElementById('management-install-action');
    var installStatus = document.getElementById('management-install-status');
    var deferredInstall = null;
    function installText(key) {
        try {
            var packs = JSON.parse(document.getElementById('management-i18n').textContent);
            var pack = packs[document.documentElement.lang] || packs['zh-TW'] || {};
            return pack[key] || key;
        } catch (error) { return key; }
    }
    if (installOpen && installDialog) {
        var standalone = false;
        try {
            standalone = (window.matchMedia && window.matchMedia('(display-mode: standalone)').matches)
                || (window.navigator && window.navigator.standalone === true);
        } catch (error) {}
        if (!standalone) installOpen.hidden = false;
        installOpen.addEventListener('click', function () {
            if (installDialog.showModal) installDialog.showModal();
            else {
                installDialog.setAttribute('data-fallback', 'open');
                installDialog.setAttribute('open', 'open');
            }
        });
        window.addEventListener('beforeinstallprompt', function (event) {
            event.preventDefault();
            deferredInstall = event;
            if (installAction) installAction.hidden = false;
        });
        window.addEventListener('appinstalled', function () {
            installOpen.hidden = true;
            if (installAction) installAction.hidden = true;
            if (installStatus) installStatus.textContent = installText('management_install_done');
        });
        if (installAction) {
            installAction.addEventListener('click', function () {
                if (!deferredInstall) {
                    if (installStatus) installStatus.textContent = installText('management_install_unavailable');
                    return;
                }
                deferredInstall.prompt();
                if (deferredInstall.userChoice) {
                    deferredInstall.userChoice.then(function () { deferredInstall = null; installAction.hidden = true; });
                } else {
                    deferredInstall = null;
                    installAction.hidden = true;
                }
            });
        }
    }
}());
