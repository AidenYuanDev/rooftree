-- migrate:up

-- One font for every resume, WenKai and Geist (resume.css)
ALTER TABLE resume DROP COLUMN font;

-- migrate:down

ALTER TABLE resume ADD COLUMN font text NOT NULL DEFAULT 'blog' CHECK (font IN ('blog', 'kai', 'sans'));
