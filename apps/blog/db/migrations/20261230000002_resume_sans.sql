-- migrate:up

-- New resumes start in sans; those already saved keep their font
ALTER TABLE resume ALTER COLUMN font SET DEFAULT 'sans';

-- migrate:down

ALTER TABLE resume ALTER COLUMN font SET DEFAULT 'blog';
