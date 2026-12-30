-- migrate:up

-- A third look: the site's own, with the painting
ALTER TABLE resume DROP CONSTRAINT resume_template_check;
ALTER TABLE resume ADD CONSTRAINT resume_template_check CHECK (template IN ('classic', 'modern', 'blog'));

-- migrate:down

UPDATE resume SET template = 'classic' WHERE template = 'blog';
ALTER TABLE resume DROP CONSTRAINT resume_template_check;
ALTER TABLE resume ADD CONSTRAINT resume_template_check CHECK (template IN ('classic', 'modern'));
