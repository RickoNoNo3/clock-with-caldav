-- SPDX-License-Identifier: BSD-3-Clause
-- Copyright (C) 2007-2016 fruux GmbH (https://fruux.com/).
CREATE TABLE propertystorage (
    id integer primary key asc NOT NULL,
    path text NOT NULL,
    name text NOT NULL,
    valuetype integer NOT NULL,
    value string
);

CREATE UNIQUE INDEX path_property ON propertystorage (path, name);
