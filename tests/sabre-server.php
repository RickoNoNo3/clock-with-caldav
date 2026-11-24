<?php
// SPDX-License-Identifier: GPL-3.0-or-later
// A loopback integration fixture with isolated state and public test credentials.
declare(strict_types=1);
umask(0077);
$sdk = getenv('CWC_SABRE_SDK');
$state = getenv('CWC_SABRE_STATE');
if (!$sdk || !$state || !is_dir($state)) { throw new RuntimeException('Configure the private SabreDAV fixture paths'); }
require $sdk . '/vendor/autoload.php';
if (ltrim(Composer\InstalledVersions::getPrettyVersion('sabre/dav'), 'v') !== '4.7.1') {
    throw new RuntimeException('Use the locked SabreDAV 4.7.1 test SDK');
}
$database = $state . '/calendar.sqlite';
$initialize = !is_file($database);
$pdo = new PDO('sqlite:' . $database);
$pdo->setAttribute(PDO::ATTR_ERRMODE, PDO::ERRMODE_EXCEPTION);
$pdo->exec('PRAGMA busy_timeout=5000');
if ($initialize) {
    foreach (['principals', 'calendars', 'locks', 'propertystorage'] as $schema) {
        $pdo->exec(file_get_contents(__DIR__ . '/sabre/schema/sqlite.' . $schema . '.sql'));
    }
    $insert = $pdo->prepare('INSERT INTO principals (uri,email,displayname) VALUES (?,?,?)');
    $insert->execute(['principals/test', 'owner@example.test', 'Calendar test user']);
    $insert->execute(['principals/test/calendar-proxy-read', null, null]);
    $insert->execute(['principals/test/calendar-proxy-write', null, null]);
}
$principals = new Sabre\DAVACL\PrincipalBackend\PDO($pdo);
$calendars = new Sabre\CalDAV\Backend\PDO($pdo);
if ($initialize) {
    $calendars->createCalendar('principals/test', 'work', [
        '{DAV:}displayname' => 'Availability test calendar',
        '{urn:ietf:params:xml:ns:caldav}supported-calendar-component-set' =>
            new Sabre\CalDAV\Xml\Property\SupportedCalendarComponentSet(['VEVENT'])
    ]);
}
$server = new Sabre\DAV\Server([
    new Sabre\DAVACL\PrincipalCollection($principals),
    new Sabre\CalDAV\CalendarRoot($principals, $calendars)
]);
$server->setBaseUri('/');
$server->addPlugin(new Sabre\DAV\Auth\Plugin(
    new Sabre\DAV\Auth\Backend\BasicCallBack(static function ($user, $password): bool {
        return $user === 'test' && hash_equals('calendar-test-password', $password);
    }), 'Clock availability test'
));
$server->addPlugin(new Sabre\DAVACL\Plugin());
$server->addPlugin(new Sabre\CalDAV\Plugin());
$server->addPlugin(new Sabre\CalDAV\Schedule\Plugin());
$server->addPlugin(new Sabre\DAV\Sync\Plugin());
$server->addPlugin(new Sabre\DAV\PropertyStorage\Plugin(new Sabre\DAV\PropertyStorage\Backend\PDO($pdo)));
$server->addPlugin(new Sabre\DAV\Locks\Plugin(new Sabre\DAV\Locks\Backend\PDO($pdo)));
$server->exec();
