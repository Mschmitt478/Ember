-- SPDX-License-Identifier: MPL-2.0
-- Synthetic rows only. The account exists for the character foreign key;
-- login is disabled, and these placeholders are not an account credential.
INSERT INTO users (id, username, s, v, email)
VALUES (9101, 'fixture-roster', REPEAT(CHAR(0), 32), '', 'roster@example.invalid');

INSERT INTO characters
  (id, account_id, realm_id, name, internal_name, race, class, gender, skin,
   face, hairstyle, haircolour, facialhair, level, zone, map, x, y, z, o,
   flags, first_login, pet_display, pet_level, pet_family)
VALUES
  (9201, 9101, 1, 'Fixtureton', 'fixtureton', 1, 1, 0, 0,
   0, 0, 0, 0, 7, 0, 4242, 12.5, -34.25, 56.75, 1.25, 0, '0', '0', '0', '0');
